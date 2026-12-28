#include "ps2_net.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>

extern "C" {
#include <kernel.h>
#include <netman.h>
#include <tcpip.h>
#include <ps2ip.h>
}
#include <sys/socket.h>
#include <fcntl.h>
#include <errno.h>
#include <thread>

namespace sc64::ps2 {

namespace {

constexpr uint32_t PKT_MAGIC = 0x53433634u; // "SC64"
constexpr uint8_t  PKT_PROTO_VER = 1;
constexpr size_t   HISTORY_SLOTS = 64;
constexpr size_t   REDUNDANT_FRAMES = 4;

enum PktType : uint8_t {
    PKT_DISCOVER_REQ  = 1,
    PKT_DISCOVER_RESP = 2,
    PKT_HELLO         = 3,
    PKT_WELCOME       = 4,
    PKT_INPUT         = 5,
    PKT_PING          = 6,
    PKT_PONG          = 7,
    PKT_BYE           = 8,
};

#pragma pack(push, 1)
struct PktHeader {
    uint32_t magic;
    uint8_t  version;
    uint8_t  type;
    uint16_t seq;
};

struct PktDiscoverResp {
    PktHeader hdr;
    char host_name[24];
    uint8_t input_delay;
};

struct PktHandshake {
    PktHeader hdr;
    uint32_t rom_crc;
    uint8_t  input_delay;
    uint8_t  reserved[3];
};

struct PktInputEntry {
    uint32_t frame;
    uint16_t buttons;
    int8_t   stick_x;
    int8_t   stick_y;
};

struct PktInput {
    PktHeader hdr;
    uint32_t checksum_frame;
    uint32_t rdram_checksum;
    uint8_t  count;
    PktInputEntry entries[REDUNDANT_FRAMES];
};

struct PktPing {
    PktHeader hdr;
    uint32_t timestamp_ms;
};
#pragma pack(pop)

struct FrameSlot {
    uint32_t frame = 0xFFFFFFFFu;
    NetInputFrame input{};
    bool valid = false;
};

std::mutex g_net_mutex;
NetConfig g_cfg{};
NetStats g_stats{};
int g_sock = -1;
bool g_ps2ip_up = false;
struct sockaddr_in g_peer_addr{};
bool g_has_peer = false;
uint16_t g_tx_seq = 0;

FrameSlot g_local_hist[HISTORY_SLOTS];
FrameSlot g_remote_hist[HISTORY_SLOTS];
NetInputFrame g_active_input[2]{};
uint32_t g_local_checksum_frame = 0;
uint32_t g_local_checksum = 0;
uint32_t g_last_ping_ms = 0;
uint32_t g_last_hello_ms = 0;
std::vector<LanHostInfo> g_lan_hosts;

uint32_t now_ms() {
    using namespace std::chrono;
    return static_cast<uint32_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void format_ip(const uint8_t ip[4], char out[20]) {
    std::snprintf(out, 20, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

void format_ip_be(uint32_t ip_be, char out[20]) {
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&ip_be);
    std::snprintf(out, 20, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

void reset_lockstep_locked() {
    for (auto& s : g_local_hist)  { s.frame = 0xFFFFFFFFu; s.valid = false; }
    for (auto& s : g_remote_hist) { s.frame = 0xFFFFFFFFu; s.valid = false; }
    g_active_input[0] = {};
    g_active_input[1] = {};
    g_stats.lockstep_frame = 0;
    g_stats.stall_frames = 0;
    g_stats.desync_detected = false;
    g_stats.rtt_ms = 0;
    // Seed initial delay frames with neutral input so lockstep starts smoothly without deadlock.
    for (uint32_t f = 0; f < g_cfg.input_delay; ++f) {
        g_local_hist[f % HISTORY_SLOTS]  = {f, {}, true};
        g_remote_hist[f % HISTORY_SLOTS] = {f, {}, true};
    }
}

void send_packet_locked(const void* data, size_t len, const struct sockaddr_in& dst) {
    if (g_sock < 0) return;
    sendto(g_sock, data, len, 0, reinterpret_cast<const struct sockaddr*>(&dst), sizeof(dst));
}

bool open_udp_socket_locked() {
    if (g_sock >= 0) return true;
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock < 0) {
        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "UDP socket failed");
        return false;
    }

    int opt = 1;
    setsockopt(g_sock, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));
    setsockopt(g_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    int flags = fcntl(g_sock, F_GETFL, 0);
    if (flags >= 0) fcntl(g_sock, F_SETFL, flags | O_NONBLOCK);

    struct sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(g_cfg.port);
    bind_addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(g_sock, reinterpret_cast<struct sockaddr*>(&bind_addr), sizeof(bind_addr)) < 0) {
        std::printf("[NET] bind(:%u) failed (errno=%d)\n", g_cfg.port, errno);
        close(g_sock);
        g_sock = -1;
        return false;
    }
    std::printf("[NET] UDP socket bound on port %u\n", g_cfg.port);
    return true;
}

void poll_rx_locked() {
    if (g_sock < 0) return;
    uint8_t buf[256];
    for (int iter = 0; iter < 16; ++iter) {
        struct sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        int n = recvfrom(g_sock, buf, sizeof(buf), 0,
                         reinterpret_cast<struct sockaddr*>(&from), &from_len);
        if (n < static_cast<int>(sizeof(PktHeader))) break;

        const auto* hdr = reinterpret_cast<const PktHeader*>(buf);
        if (hdr->magic != PKT_MAGIC || hdr->version != PKT_PROTO_VER) continue;

        switch (hdr->type) {
            case PKT_DISCOVER_REQ:
                if (g_stats.state == NetState::Hosting) {
                    PktDiscoverResp resp{};
                    resp.hdr = {PKT_MAGIC, PKT_PROTO_VER, PKT_DISCOVER_RESP, ++g_tx_seq};
                    std::snprintf(resp.host_name, sizeof(resp.host_name), "PS2-SC64-%s", g_stats.local_ip);
                    resp.input_delay = g_cfg.input_delay;
                    send_packet_locked(&resp, sizeof(resp), from);
                }
                break;

            case PKT_DISCOVER_RESP:
                if (n >= static_cast<int>(sizeof(PktDiscoverResp))) {
                    const auto* resp = reinterpret_cast<const PktDiscoverResp*>(buf);
                    const uint32_t ip_be = from.sin_addr.s_addr;
                    bool found = false;
                    for (auto& h : g_lan_hosts) {
                        if (h.ip_be == ip_be) {
                            h.last_seen_ms = now_ms();
                            found = true;
                            break;
                        }
                    }
                    if (!found && g_lan_hosts.size() < 8) {
                        LanHostInfo info{};
                        info.ip_be = ip_be;
                        format_ip_be(ip_be, info.ip_str);
                        std::strncpy(info.host_name, resp->host_name, sizeof(info.host_name) - 1);
                        info.last_seen_ms = now_ms();
                        g_lan_hosts.push_back(info);
                    }
                }
                break;

            case PKT_HELLO:
                if (g_stats.state == NetState::Hosting && n >= static_cast<int>(sizeof(PktHandshake))) {
                    const auto* hs = reinterpret_cast<const PktHandshake*>(buf);
                    if (hs->rom_crc == 0x0684FBFBu) {
                        g_peer_addr = from;
                        g_has_peer = true;
                        format_ip_be(from.sin_addr.s_addr, g_stats.peer_ip);
                        PktHandshake wel{};
                        wel.hdr = {PKT_MAGIC, PKT_PROTO_VER, PKT_WELCOME, ++g_tx_seq};
                        wel.rom_crc = 0x0684FBFBu;
                        wel.input_delay = g_cfg.input_delay;
                        send_packet_locked(&wel, sizeof(wel), g_peer_addr);
                        reset_lockstep_locked();
                        g_stats.state = NetState::InMatch;
                        g_stats.is_host = true;
                        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg),
                                      "Connected P2: %s", g_stats.peer_ip);
                    }
                }
                break;

            case PKT_WELCOME:
                if (g_stats.state == NetState::Joining && n >= static_cast<int>(sizeof(PktHandshake))) {
                    const auto* hs = reinterpret_cast<const PktHandshake*>(buf);
                    if (hs->rom_crc == 0x0684FBFBu) {
                        g_peer_addr = from;
                        g_has_peer = true;
                        g_cfg.input_delay = hs->input_delay > 0 && hs->input_delay <= 6 ? hs->input_delay : 2;
                        format_ip_be(from.sin_addr.s_addr, g_stats.peer_ip);
                        reset_lockstep_locked();
                        g_stats.state = NetState::InMatch;
                        g_stats.is_host = false;
                        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg),
                                      "Connected Host: %s", g_stats.peer_ip);
                    }
                }
                break;

            case PKT_INPUT:
                if (g_stats.state == NetState::InMatch && n >= static_cast<int>(sizeof(PktHeader) + 9)) {
                    const auto* pkt = reinterpret_cast<const PktInput*>(buf);
                    const uint8_t cnt = pkt->count > REDUNDANT_FRAMES ? REDUNDANT_FRAMES : pkt->count;
                    for (uint8_t i = 0; i < cnt; ++i) {
                        const auto& e = pkt->entries[i];
                        auto& slot = g_remote_hist[e.frame % HISTORY_SLOTS];
                        if (!slot.valid || slot.frame < e.frame) {
                            slot.frame = e.frame;
                            slot.input = {e.buttons, e.stick_x, e.stick_y};
                            slot.valid = true;
                        }
                    }
                    if (pkt->checksum_frame != 0 && pkt->checksum_frame == g_local_checksum_frame &&
                        pkt->rdram_checksum != g_local_checksum) {
                        g_stats.desync_detected = true;
                    }
                }
                break;

            case PKT_PING:
                if (n >= static_cast<int>(sizeof(PktPing))) {
                    PktPing pong = *reinterpret_cast<const PktPing*>(buf);
                    pong.hdr.type = PKT_PONG;
                    send_packet_locked(&pong, sizeof(pong), from);
                }
                break;

            case PKT_PONG:
                if (n >= static_cast<int>(sizeof(PktPing))) {
                    const auto* pong = reinterpret_cast<const PktPing*>(buf);
                    const uint32_t t = now_ms();
                    if (t >= pong->timestamp_ms) {
                        g_stats.rtt_ms = t - pong->timestamp_ms;
                    }
                }
                break;

            case PKT_BYE:
                if (g_stats.state == NetState::InMatch) {
                    g_stats.state = NetState::Ready;
                    g_has_peer = false;
                    std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "Peer disconnected");
                }
                break;
        }
    }
}

} // namespace

NetConfig& net_config() { return g_cfg; }

void net_load_config() {
    FILE* fp = std::fopen("mc0:/STARCRAFT64/net.cfg", "rb");
    if (!fp) fp = std::fopen("mass:sc64_net.cfg", "rb");
    if (!fp) return;
    NetConfig tmp{};
    if (std::fread(&tmp, 1, sizeof(tmp), fp) == sizeof(tmp)) {
        if (tmp.port >= 1024 && tmp.input_delay >= 1 && tmp.input_delay <= 6) {
            g_cfg = tmp;
        }
    }
    std::fclose(fp);
}

void net_save_config() {
    FILE* fp = std::fopen("mc0:/STARCRAFT64/net.cfg", "wb");
    if (!fp) fp = std::fopen("mass:sc64_net.cfg", "wb");
    if (!fp) return;
    std::fwrite(&g_cfg, 1, sizeof(g_cfg), fp);
    std::fclose(fp);
}

bool net_init(bool smap_loaded) {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    net_load_config();
    if (!smap_loaded) {
        g_stats.state = NetState::Disabled;
        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "No Network Adapter (DEV9/SMAP)");
        return false;
    }

    g_stats.state = NetState::Initializing;
    std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "Initializing SMAP/lwIP...");

    if (NetManInit() != 0) {
        g_stats.state = NetState::Error;
        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "NetManInit failed");
        return false;
    }

    ip4_addr_t ip{}, nm{}, gw{};
    if (g_cfg.use_dhcp) {
        IP4_ADDR(&ip, 0, 0, 0, 0);
        IP4_ADDR(&nm, 0, 0, 0, 0);
        IP4_ADDR(&gw, 0, 0, 0, 0);
    } else {
        IP4_ADDR(&ip, g_cfg.ip[0], g_cfg.ip[1], g_cfg.ip[2], g_cfg.ip[3]);
        IP4_ADDR(&nm, g_cfg.mask[0], g_cfg.mask[1], g_cfg.mask[2], g_cfg.mask[3]);
        IP4_ADDR(&gw, g_cfg.gw[0], g_cfg.gw[1], g_cfg.gw[2], g_cfg.gw[3]);
    }

    if (ps2ipInit(&ip, &nm, &gw) == 0) {
        g_stats.state = NetState::Error;
        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "ps2ipInit failed");
        return false;
    }
    g_ps2ip_up = true;

    // Wait briefly for Ethernet link up (non-fatal if cable unplugged)
    int link_up = 0;
    for (int i = 0; i < 30; ++i) {
        if (NetManIoctl(NETMAN_NETIF_IOCTL_GET_LINK_STATUS, nullptr, 0, nullptr, 0) == NETMAN_NETIF_ETH_LINK_STATE_UP) {
            link_up = 1;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (!link_up) {
        g_stats.state = NetState::LinkDown;
        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "Ethernet link down");
        return false;
    }

    if (g_cfg.use_dhcp) {
        t_ip_info info{};
        char ifname[] = "sm0";
        if (ps2ip_getconfig(ifname, &info) >= 0) {
            info.dhcp_enabled = 1;
            ps2ip_setconfig(&info);
            // Wait up to 3s for DHCP lease; fall back to configured static IP if no DHCP server.
            for (int i = 0; i < 30; ++i) {
                if (ps2ip_getconfig(ifname, &info) >= 0 && info.ipaddr.s_addr != 0) {
                    format_ip_be(info.ipaddr.s_addr, g_stats.local_ip);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (info.ipaddr.s_addr == 0) {
                info.dhcp_enabled = 0;
                std::memcpy(&info.ipaddr.s_addr,  g_cfg.ip,   4);
                std::memcpy(&info.netmask.s_addr, g_cfg.mask, 4);
                std::memcpy(&info.gw.s_addr,      g_cfg.gw,   4);
                ps2ip_setconfig(&info);
                format_ip(g_cfg.ip, g_stats.local_ip);
            }
        }
    } else {
        format_ip(g_cfg.ip, g_stats.local_ip);
    }

    open_udp_socket_locked();
    g_stats.state = NetState::Ready;
    std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "Online %s:%u", g_stats.local_ip, g_cfg.port);
    std::printf("[NET] PS2 Network ready: %s\n", g_stats.status_msg);
    return true;
}

void net_shutdown() {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    if (g_sock >= 0) {
        close(g_sock);
        g_sock = -1;
    }
    if (g_ps2ip_up) {
        ps2ipDeinit();
        NetManDeinit();
        g_ps2ip_up = false;
    }
    g_stats.state = NetState::Disabled;
}

bool net_host_start() {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    if (g_stats.state != NetState::Ready && g_stats.state != NetState::Hosting && g_stats.state != NetState::Joining) {
        return false;
    }
    if (!open_udp_socket_locked()) return false;
    g_has_peer = false;
    g_stats.is_host = true;
    g_stats.state = NetState::Hosting;
    std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "Hosting on %s:%u...", g_stats.local_ip, g_cfg.port);
    return true;
}

bool net_join_start(const uint8_t target_ip[4]) {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    if (g_stats.state != NetState::Ready && g_stats.state != NetState::Hosting && g_stats.state != NetState::Joining) {
        return false;
    }
    if (!open_udp_socket_locked()) return false;
    std::memcpy(g_cfg.peer_ip, target_ip, 4);
    g_peer_addr = {};
    g_peer_addr.sin_family = AF_INET;
    g_peer_addr.sin_port = htons(g_cfg.port);
    uint8_t* dst = reinterpret_cast<uint8_t*>(&g_peer_addr.sin_addr.s_addr);
    std::memcpy(dst, target_ip, 4);
    g_has_peer = true;
    g_stats.is_host = false;
    g_stats.state = NetState::Joining;
    format_ip(target_ip, g_stats.peer_ip);
    std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "Joining %s:%u...", g_stats.peer_ip, g_cfg.port);
    g_last_hello_ms = 0;
    return true;
}

void net_disconnect() {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    if (g_has_peer && g_sock >= 0) {
        PktHeader bye{PKT_MAGIC, PKT_PROTO_VER, PKT_BYE, ++g_tx_seq};
        send_packet_locked(&bye, sizeof(bye), g_peer_addr);
    }
    g_has_peer = false;
    if (g_ps2ip_up) {
        g_stats.state = NetState::Ready;
        std::snprintf(g_stats.status_msg, sizeof(g_stats.status_msg), "Online %s:%u", g_stats.local_ip, g_cfg.port);
    }
}

void net_lan_scan() {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    if (!g_ps2ip_up || !open_udp_socket_locked()) return;
    g_lan_hosts.clear();
    struct sockaddr_in bcast{};
    bcast.sin_family = AF_INET;
    bcast.sin_port = htons(g_cfg.port);
    bcast.sin_addr.s_addr = INADDR_BROADCAST;
    PktHeader req{PKT_MAGIC, PKT_PROTO_VER, PKT_DISCOVER_REQ, ++g_tx_seq};
    send_packet_locked(&req, sizeof(req), bcast);
}

std::vector<LanHostInfo> net_lan_hosts() {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    return g_lan_hosts;
}

void net_tick_frame(const NetInputFrame& local_input, uint32_t rdram_checksum) {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    if (!g_ps2ip_up || g_sock < 0) return;

    poll_rx_locked();
    const uint32_t t = now_ms();

    if (g_stats.state == NetState::Joining && g_has_peer && (t - g_last_hello_ms >= 250)) {
        g_last_hello_ms = t;
        PktHandshake hs{};
        hs.hdr = {PKT_MAGIC, PKT_PROTO_VER, PKT_HELLO, ++g_tx_seq};
        hs.rom_crc = 0x0684FBFBu;
        hs.input_delay = g_cfg.input_delay;
        send_packet_locked(&hs, sizeof(hs), g_peer_addr);
    }

    if (g_stats.state != NetState::InMatch || !g_has_peer) return;

    // Periodic RTT ping every 1 second
    if (t - g_last_ping_ms >= 1000) {
        g_last_ping_ms = t;
        PktPing ping{{PKT_MAGIC, PKT_PROTO_VER, PKT_PING, ++g_tx_seq}, t};
        send_packet_locked(&ping, sizeof(ping), g_peer_addr);
    }

    // Queue local input for (lockstep_frame + input_delay)
    const uint32_t target_frame = g_stats.lockstep_frame + g_cfg.input_delay;
    g_local_hist[target_frame % HISTORY_SLOTS] = {target_frame, local_input, true};

    if ((g_stats.lockstep_frame & 63u) == 0u) {
        g_local_checksum_frame = g_stats.lockstep_frame;
        g_local_checksum = rdram_checksum;
    }

    // Send redundant UDP packet with current + last 3 frames
    PktInput pkt{};
    pkt.hdr = {PKT_MAGIC, PKT_PROTO_VER, PKT_INPUT, ++g_tx_seq};
    pkt.checksum_frame = g_local_checksum_frame;
    pkt.rdram_checksum = g_local_checksum;
    pkt.count = 0;
    for (uint32_t i = 0; i < REDUNDANT_FRAMES && target_frame >= i; ++i) {
        const uint32_t f = target_frame - i;
        const auto& s = g_local_hist[f % HISTORY_SLOTS];
        if (s.valid && s.frame == f) {
            pkt.entries[pkt.count++] = {f, s.input.buttons, s.input.stick_x, s.input.stick_y};
        }
    }
    send_packet_locked(&pkt, sizeof(pkt), g_peer_addr);

    // Advance lockstep if both local and remote inputs for current frame are present
    const uint32_t cur = g_stats.lockstep_frame;
    const auto& ls = g_local_hist[cur % HISTORY_SLOTS];
    const auto& rs = g_remote_hist[cur % HISTORY_SLOTS];
    if (ls.valid && ls.frame == cur && rs.valid && rs.frame == cur) {
        if (g_stats.is_host) {
            g_active_input[0] = ls.input;
            g_active_input[1] = rs.input;
        } else {
            g_active_input[0] = rs.input;
            g_active_input[1] = ls.input;
        }
        ++g_stats.lockstep_frame;
    } else {
        ++g_stats.stall_frames;
    }
}

bool net_is_in_match() {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    return g_stats.state == NetState::InMatch;
}

bool net_get_player_input(int player, NetInputFrame& out) {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    if (g_stats.state != NetState::InMatch || player < 0 || player > 1) return false;
    out = g_active_input[player];
    return true;
}

NetStats net_get_stats() {
    std::lock_guard<std::mutex> lock(g_net_mutex);
    return g_stats;
}

} // namespace sc64::ps2
