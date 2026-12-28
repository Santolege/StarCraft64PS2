#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace sc64::ps2 {

constexpr uint16_t SC64_NET_PORT = 6112; // Classic StarCraft / Battle.net UDP port

enum class NetState : uint8_t {
    Disabled = 0,
    Initializing,
    LinkDown,
    Ready,          // Network up, idle
    Hosting,        // Waiting for Player 2 to connect
    Joining,        // Sending HELLO to Host IP
    InMatch,        // Connected & running deterministic lockstep 2P
    Error
};

struct NetInputFrame {
    uint16_t buttons = 0;
    int8_t stick_x = 0;
    int8_t stick_y = 0;
};

struct LanHostInfo {
    uint32_t ip_be = 0; // network byte order
    char ip_str[20]{};
    char host_name[24]{};
    uint32_t last_seen_ms = 0;
};

struct NetConfig {
    bool use_dhcp = true;
    uint8_t ip[4]      = {192, 168, 1, 50};
    uint8_t mask[4]    = {255, 255, 255, 0};
    uint8_t gw[4]      = {192, 168, 1, 1};
    uint8_t peer_ip[4] = {192, 168, 1, 51};
    uint16_t port      = SC64_NET_PORT;
    uint8_t input_delay = 2; // 1..6 VI frames (2 frames = ~33ms @ 60Hz)
};

struct NetStats {
    NetState state = NetState::Disabled;
    bool is_host = false;
    char local_ip[20] = "0.0.0.0";
    char peer_ip[20]  = "0.0.0.0";
    uint32_t rtt_ms = 0;
    uint32_t lockstep_frame = 0;
    uint32_t stall_frames = 0;
    bool desync_detected = false;
    char status_msg[64] = "Offline";
};

// Initialize PS2 Network Adapter (NETMAN + SMAP + ps2ip lwIP).
bool net_init(bool smap_loaded);
void net_shutdown();

NetConfig& net_config();
void net_save_config();
void net_load_config();

// Start hosting a 2P match (Player 1) or joining a host IP (Player 2).
bool net_host_start();
bool net_join_start(const uint8_t target_ip[4]);
void net_disconnect();

// Broadcast LAN discovery ping and list discovered PS2 hosts.
void net_lan_scan();
std::vector<LanHostInfo> net_lan_hosts();

// Called once per VI frame: sends local input, receives peer packets, advances lockstep.
void net_tick_frame(const NetInputFrame& local_input, uint32_t rdram_checksum);

bool net_is_in_match();
bool net_get_player_input(int player, NetInputFrame& out);
NetStats net_get_stats();

} // namespace sc64::ps2
