/*
 * ovl.h -- code overlays on core A: a mode's code loaded on demand from the firmware slot.
 *
 * Core A's resident code is capped by what the boot ROM loads: FW_CODE in firmware_ap.ld ends
 * where the reference image's resident span ends, below the ROM's own copies into the fonts
 * window (tools/pack_fw1.py rows 0 and 2), so it cannot grow. Stock has the same limit and the
 * same answer: its modules m00..m78 load into code windows on demand, each CRC-checked
 * (snowsky_echo_mini docs/RESEARCH.md "Overlay modules", docs/IMAGE_FORMAT.md entries 1-63).
 *
 * The window is core-A SRAM no one else uses (firmware_ap.ld OVL_WIN, docs/MEMORY_MAP.md), one
 * overlay in it at a time. Each overlay is an output section of the one core-A link (so it
 * calls resident code directly, and the linker checks every call), stored in the image's module
 * table (tools/make_fw1.py --module) by tools/ovl_pack.py, which also sets its CRC. Resident
 * code never names a symbol inside an overlay (NOCROSSREFS_TO in firmware_ap.ld fails the link
 * if it does): it reaches one only through ovl_get(), which returns the overlay's own table of
 * entry points (startup/ap_ovl.c has the tables and the gates in front of them).
 *
 * What may go in an overlay: code that runs in a mode the user enters and leaves (the USB DAC,
 * USB-C earphones, the Developer tests), never what the recovery path needs (boot, the boot
 * guard, Recovery, the updater and slot repair, the way back to stock, the rockusb route, the
 * crash record): those must work with every overlay in the slot damaged. docs/MEMORY_MAP.md:
 * how to put a feature in one.
 */
#ifndef RECHORD_OVL_H
#define RECHORD_OVL_H

#include <stdint.h>

/* OVL_FSW: the file-system writer (services/fs_write_ext.c), the file system's window's only one */
/* OVL_LWALK, OVL_LBUILD: the library job's walk and build, by turns in the library's phase window */
/* OVL_NPX: Now Playing's Lyrics and Up Next views (ui/np_extra.c, services/lyrics.c), the modes' window */
/* OVL_VIZ: Now Playing's Spectrum view (ui/spectrum.c), the modes' window */
/* OVL_LAY: layouts (ui/layout.c, docs/LAYOUTS.md): Now Playing's cover view, the modes' window */
/* OVL_LAYB: the built-in layouts' text (ui/layout_text.c), in the library job's phase window */
/* OVL_PRG: the program loader (services/programs.c, docs/PROGRAMS.md), in the library job's phase window */
/* OVL_KIDS: the kids mode's screens (ui/kids.c), the modes' window */
enum { OVL_NONE = 0, OVL_USBDAC, OVL_USBOUT, OVL_DEV, OVL_FSW, OVL_LIB, OVL_LIBTAG, OVL_LWALK, OVL_LBUILD, OVL_NPX,
       OVL_VIZ, OVL_LAY, OVL_LAYB, OVL_PRG, OVL_KIDS, OVL_COUNT };

#define OVL_MAGIC 0x314C564Fu        /* "OVL1" */

/* A function of a mostly resident file that belongs in overlay <name> (usbdac, npx, viz, dev, lwalk,
 * lib): firmware_ap.ld places it by this section, not by its object's name, so the file can still be
 * link-time optimised (an LTO build's code comes out of new objects). Its string literals follow it
 * (GCC puts them in .rodata.ovl_<name>.str1.1); a static const table it uses does not, and takes
 * OVL_RODATA(<name>). Resident code still never calls it (NOCROSSREFS_TO in firmware_ap.ld).
 * A string it shares with resident code is emitted once per compiled unit: the LTO link compiles each
 * function apart (-flto-partition=max, the Makefile), so each keeps its own copy. LTO=0 compiles a
 * file as one unit, so there its strings stay resident (a section name GCC derives no .rodata from). */
#if defined(RECHORD_SIM)
/* The simulator links everything resident, and Mach-O (macOS) refuses ELF section names. */
#define OVL_TEXT(name)
#define OVL_RODATA(name)
#elif defined(OVL_STR_RESIDENT)
#define OVL_TEXT(name)   __attribute__((section(".ovl_text_" #name)))
#define OVL_RODATA(name) __attribute__((section(".rodata.ovl_" #name)))
#else
#define OVL_TEXT(name)   __attribute__((section(".text.ovl_" #name)))
#define OVL_RODATA(name) __attribute__((section(".rodata.ovl_" #name)))
#endif

/* The first bytes of every overlay (startup/ap_ovl.c, placed first by firmware_ap.ld). */
typedef struct {
    uint32_t magic;                  /* OVL_MAGIC */
    uint32_t abi;                    /* __ovl_abi of the link it came from (the Makefile: a hash
                                      * of every core-A object and the linker script) */
    uint32_t id;                     /* OVL_* */
    uint32_t len;                    /* bytes, this header included */
    uint32_t crc;                    /* ovl_crc() of all len bytes, this field as 0 (tools/ovl_pack.py) */
    const void *api;                 /* the overlay's entry points (its struct, startup/ap_ovl.c) */
} ovl_hdr_t;

/* One per overlay, resident (startup/ap_ovl.c). */
typedef struct {
    const char *module;              /* its name in the module table (Makefile OVL_MODULES) */
    const char *what;                /* for the refusal: "USB DAC" */
    void (*stop)(void);              /* leaves its mode before another overlay takes the window
                                      * (runs while it is still loaded); NULL: nothing to leave */
    uint8_t win;                     /* 0: the modes' window (OVL_WIN); 1: the library's (OVL_LIB);
                                      * 2: the file system's (OVL_FS); 3: the library's phase window
                                      * (OVL_LPH). 1 and 2 (firmware_ap.ld) hold one overlay each,
                                      * loaded once, never replaced; 3 holds the library job's walk
                                      * or its build, swapped only by the job (services/lib_job.c),
                                      * never while code in it runs */
} ovl_desc_t;

extern const ovl_desc_t ovl_desc[OVL_COUNT];
/* Words in resident RAM an overlay may point into the window (the USB interrupt's hook): cleared,
 * and the fault logged, before the window is overwritten. NULL-terminated (startup/ap_ovl.c). */
extern void *volatile *const ovl_hooks[];
/* The overlay's entry points, loaded first if it is not in the window. NULL = refused: missing,
 * damaged, built for another resident image (then never read again this boot, logged once), or
 * the window busy (code in it is still running). Never from an interrupt. */
const void *ovl_get(unsigned id);
/* The entry points if it is loaded now, else NULL; never loads (for calls that only matter while
 * its mode runs: a poll, a status). */
const void *ovl_if(unsigned id);
/* ovl_get() then entry n of an overlay whose api is a table of void (*)(void). */
void ovl_run(unsigned id, unsigned n);
unsigned ovl_current(void);          /* OVL_NONE or the overlay in the modes' window */
const char *ovl_why(unsigned id);    /* why ovl_get(id) last refused ("damaged (CRC)"), or NULL */
/* +1 before a call into the window, -1 after it: while any runs, no other overlay is loaded into
 * the modes' window (the gates in startup/ap_ovl.c do it; ovl_run() too). The library's and the
 * file system's windows have one overlay each, never replaced: their calls need no hold. */
void ovl_hold(int d);

/* A program (services/programs.c) takes the modes', the library's and the file system's windows
 * (on = 1): the overlays in them leave (stop hooks, hooks cleared) and no overlay is loaded into
 * them until on = 0 (ovl_get refuses: "busy"). Then they load again on demand (the library: its
 * caller's ovl_get). Never from code in those windows. */
void ovl_take(int on);
/* The CRC the headers carry: services/fw_update.c's (poly 0x04C10DB7, MSB first, init 0). */
uint32_t ovl_crc(const void *p, uint32_t n);

#endif
