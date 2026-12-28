// Embedded PS2SDK IOP IRX modules (paths supplied via -I to assembler)
.section .rodata
.balign 16

.macro EMBED_IRX sym, file
.global \sym\()_start
.global \sym\()_size
\sym\()_start:
    .incbin "\file"
\sym\()_end:
.balign 4
\sym\()_size:
    .word \sym\()_end - \sym\()_start
.balign 16
.endm

EMBED_IRX irx_iomanX,      "iomanX.irx"
EMBED_IRX irx_fileXio,     "fileXio.irx"
EMBED_IRX irx_freesio2,    "freesio2.irx"
EMBED_IRX irx_freepad,     "freepad.irx"
EMBED_IRX irx_mcman,       "mcman.irx"
EMBED_IRX irx_mcserv,      "mcserv.irx"
EMBED_IRX irx_freesd,      "freesd.irx"
EMBED_IRX irx_audsrv,      "audsrv.irx"
EMBED_IRX irx_ps2dev9,     "ps2dev9.irx"
EMBED_IRX irx_netman,      "netman.irx"
EMBED_IRX irx_smap,        "smap.irx"
EMBED_IRX irx_usbd,        "usbd.irx"
EMBED_IRX irx_bdm,         "bdm.irx"
EMBED_IRX irx_bdmfs_fatfs, "bdmfs_fatfs.irx"
EMBED_IRX irx_usbmass_bd,  "usbmass_bd.irx"
EMBED_IRX irx_ps2mouse,    "ps2mouse.irx"
EMBED_IRX irx_ps2kbd,      "ps2kbd.irx"
