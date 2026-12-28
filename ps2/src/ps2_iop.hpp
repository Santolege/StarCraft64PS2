#pragma once
#include <mutex>

namespace sc64::ps2 {

// Global EE-side mutex serializing IOP SIF RPC calls (cdrom0:, pad, mouse, kbd, audsrv).
std::mutex& sif_rpc_mutex();

struct IopStatus {
    bool sio2_loaded = false;
    bool pad_loaded = false;
    bool mc_loaded = false;
    bool audsrv_loaded = false;
    bool filexio_loaded = false;
    bool usb_loaded = false;
    bool mouse_loaded = false;
    bool kbd_loaded = false;
    bool net_loaded = false;
};

// Reboots IOP cleanly and loads embedded PS2SDK IRX modules for pads, MC, SPU2, USB, and Ethernet (SMAP/DEV9).
IopStatus init_iop_modules();

} // namespace sc64::ps2
