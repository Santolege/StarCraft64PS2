#include "ps2_iop.hpp"

#include <cstdio>
#include <kernel.h>
#include <sifrpc.h>
#include <iopcontrol.h>
#include <iopheap.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <libcdvd.h>

extern "C" {
    extern unsigned char irx_iomanX_start[];      extern unsigned int irx_iomanX_size;
    extern unsigned char irx_fileXio_start[];     extern unsigned int irx_fileXio_size;
    extern unsigned char irx_freesio2_start[];    extern unsigned int irx_freesio2_size;
    extern unsigned char irx_freepad_start[];     extern unsigned int irx_freepad_size;
    extern unsigned char irx_mcman_start[];       extern unsigned int irx_mcman_size;
    extern unsigned char irx_mcserv_start[];      extern unsigned int irx_mcserv_size;
    extern unsigned char irx_freesd_start[];      extern unsigned int irx_freesd_size;
    extern unsigned char irx_audsrv_start[];      extern unsigned int irx_audsrv_size;
    extern unsigned char irx_ps2dev9_start[];     extern unsigned int irx_ps2dev9_size;
    extern unsigned char irx_netman_start[];      extern unsigned int irx_netman_size;
    extern unsigned char irx_smap_start[];        extern unsigned int irx_smap_size;
    extern unsigned char irx_usbd_start[];        extern unsigned int irx_usbd_size;
    extern unsigned char irx_bdm_start[];         extern unsigned int irx_bdm_size;
    extern unsigned char irx_bdmfs_fatfs_start[]; extern unsigned int irx_bdmfs_fatfs_size;
    extern unsigned char irx_usbmass_bd_start[];  extern unsigned int irx_usbmass_bd_size;
    extern unsigned char irx_ps2mouse_start[];    extern unsigned int irx_ps2mouse_size;
    extern unsigned char irx_ps2kbd_start[];      extern unsigned int irx_ps2kbd_size;
}

namespace sc64::ps2 {

std::mutex& sif_rpc_mutex() {
    static std::mutex m;
    return m;
}

namespace {
bool load_buf(const char* name, void* ptr, unsigned int size) {
    int ret = 0;
    int id = SifExecModuleBuffer(ptr, static_cast<int>(size), 0, nullptr, &ret);
    if (id < 0 || ret == 1) {
        std::printf("[IOP] Failed to load %s (id=%d ret=%d)\n", name, id, ret);
        return false;
    }
    std::printf("[IOP] Loaded %s (id=%d)\n", name, id);
    return true;
}
} // namespace

IopStatus init_iop_modules() {
    IopStatus st{};

    SifInitRpc(0);
    while (!SifIopReset("", 0)) {}
    while (!SifIopSync()) {}
    SifInitRpc(0);
    SifLoadFileInit();
    SifInitIopHeap();

    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();
    sbv_patch_fileio();

    // Extended filesystem I/O
    bool iox = load_buf("iomanX", irx_iomanX_start, irx_iomanX_size);
    st.filexio_loaded = iox && load_buf("fileXio", irx_fileXio_start, irx_fileXio_size);

    // Controllers & Memory Cards
    st.sio2_loaded = load_buf("freesio2", irx_freesio2_start, irx_freesio2_size);
    if (st.sio2_loaded) {
        st.pad_loaded = load_buf("freepad", irx_freepad_start, irx_freepad_size);
        bool mcm = load_buf("mcman", irx_mcman_start, irx_mcman_size);
        st.mc_loaded = mcm && load_buf("mcserv", irx_mcserv_start, irx_mcserv_size);
    }

    // SPU2 Audio
    bool sd = load_buf("freesd", irx_freesd_start, irx_freesd_size);
    if (sd) {
        st.audsrv_loaded = load_buf("audsrv", irx_audsrv_start, irx_audsrv_size);
    }

    // USB Mass Storage (mass:), USB Mouse & USB Keyboard
    bool usbd = load_buf("usbd", irx_usbd_start, irx_usbd_size);
    bool bdm = load_buf("bdm", irx_bdm_start, irx_bdm_size);
    if (usbd && bdm) {
        bool fat = load_buf("bdmfs_fatfs", irx_bdmfs_fatfs_start, irx_bdmfs_fatfs_size);
        st.usb_loaded = fat && load_buf("usbmass_bd", irx_usbmass_bd_start, irx_usbmass_bd_size);
    }
    if (usbd) {
        st.mouse_loaded = load_buf("ps2mouse", irx_ps2mouse_start, irx_ps2mouse_size);
        st.kbd_loaded   = load_buf("ps2kbd", irx_ps2kbd_start, irx_ps2kbd_size);
    }

    // Network Adapter (DEV9 + NETMAN + SMAP) — works on real PS2 + PCSX2 DEV9
    bool dev9 = load_buf("ps2dev9", irx_ps2dev9_start, irx_ps2dev9_size);
    if (dev9) {
        bool netman = load_buf("netman", irx_netman_start, irx_netman_size);
        if (netman) {
            st.net_loaded = load_buf("smap", irx_smap_start, irx_smap_size);
        }
    }

    // Initialize CD/DVD subsystem (non-blocking)
    sceCdInit(SCECdINoD);

    return st;
}

} // namespace sc64::ps2
