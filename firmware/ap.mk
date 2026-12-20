# firmware/ap.mk -- core A's build inputs: its sources, include roots, compile and link flags, its
# overlays. The rules are the root Makefile's (cfw-ap, cfw-img). Linker contract: firmware/firmware_ap.ld.
#
# Not linked: firmware/services/fs_host.c (the simulator's and the host tests' file system; the device's
# is fs_target.c). The SDK-era code (firmware/rockchip, the first player, dsp, modules, the hybrid-era
# glue) is in archive/ since 2026-11-25.
#
# NOTE on -std: the Makefile's COMMON_FLAGS passes no -std (default gnu17).
# The clean-room sources are C99 (ui.mk uses -std=c99) and do NOT compile
# under -std=gnu89 (for-loop initial declarations in ui/settings_schema.c
# and libc/math_min.c), so this fragment matches the Makefile: no -std.
#
# NOTE on weak stubs: firmware/startup/ap_main.c carries weak link stubs
# (rechord_startup_entry for the legacy vectors.c table, settings_view_load/
# settings_view_save until the storage adapters exist, strchr/strrchr until
# they move into firmware/libc/str.c, and fopen/fgets/fgetc/feof/fclose for
# theme_file.c) so the link closes with zero undefined symbols.  Each is a
# stub/provisional only and is reported in the milestone-1a report.
# panel_init_sequence is NOT stubbed: the real panel_init_rknanoc.c is in
# AP_DRIVER_SRCS above.

AP_LDSCRIPT := firmware/firmware_ap.ld

# ---- link inputs (the clean-room tree) ---------------------------------
# startup: vector table + reset recipe (ap_startup.c) and the minimal AP
# main + weak link stubs (ap_main.c).
AP_STARTUP_SRCS := \
  firmware/startup/ap_startup.c \
  firmware/startup/vectors.c \
  firmware/startup/ap_main.c \
  firmware/startup/ap_ui.c \
  firmware/startup/ap_bt.c \
  firmware/startup/ap_tick.c \
  firmware/startup/ap_bg.c \
  firmware/startup/ap_ovl.c

# UI layer (same set as $(UI_SRCS) in firmware/ui/ui.mk).
AP_UI_SRCS := \
  firmware/ui/ui.c \
  firmware/ui/frame.c \
  firmware/ui/nav.c \
  firmware/ui/screens.c \
  firmware/ui/eq_page.c \
  firmware/ui/lib_ui.c

# Drivers: the TARGET panel backend + the panel init sequence tables
# (same set as $(DRIVERS_TARGET_SRCS) in firmware/drivers/drivers.mk,
# including panel_init_rknanoc.c from DRIVERS_COMMON_SRCS).
AP_DRIVER_SRCS := \
  firmware/drivers/display.c \
  firmware/drivers/font.c \
  firmware/drivers/font8x8.c \
  firmware/drivers/panel_init_rknanoc.c \
  firmware/drivers/panel_io_rknanoc.c \
  firmware/drivers/emmc_rknanoc.c \
  firmware/drivers/usb_msc_rknanoc.c \
  firmware/drivers/usb_cdc_rknanoc.c \
  firmware/drivers/usb_uac_rknanoc.c \
  firmware/drivers/usb_probe_rknanoc.c \
  firmware/drivers/usb_out_rknanoc.c \
  firmware/drivers/dac_cs43131.c \
  firmware/drivers/board_rknanoc.c \
  firmware/drivers/clock_rknanoc.c \
  firmware/drivers/bt_jieli.c \
  firmware/drivers/text.c \
  firmware/drivers/text_load.c \
  firmware/drivers/icons.c \
  firmware/drivers/fonts/fonts_s8.c
# (firmware/drivers/fonts/icons_data.c: the image's "icons" module now, tools/icons_bin.py; the simulator
#  and the host tests still link it)

# Services: settings/log/input + the target fs backend (same set as
# $(SERVICES_TARGET_SRCS) in firmware/services/services.mk).
AP_SERVICE_SRCS := \
  firmware/services/log.c \
  firmware/services/input.c \
  firmware/services/fw_update.c \
  firmware/services/bootguard.c \
  firmware/services/bootcrumb.c \
  firmware/services/watchdog.c \
  firmware/services/scratch.c \
  firmware/services/fs_target.c \
  firmware/services/fs_write_ext.c \
  firmware/services/sdcard.c \
  firmware/services/cjk_font.c \
  firmware/services/sd_selftest.c \
  firmware/services/selftest.c \
  firmware/services/programs.c \
  firmware/services/prg_cdc.c \
  firmware/services/prg_sound.c \
  firmware/services/gilb_move.c \
  firmware/ui/layout.c \
  firmware/ui/layout_text.c \
  firmware/ui/retro_tags.c \
  firmware/services/screenshot.c \
  firmware/services/tags.c \
  firmware/services/modules.c \
  firmware/services/dirlist.c \
  firmware/services/queue.c \
  firmware/services/config.c \
  firmware/services/power.c \
  firmware/services/cpuclk.c \
  firmware/services/bt_proto.c \
  firmware/services/keyseq.c \
  firmware/services/bt_keys.c \
  firmware/services/ovl.c \
  firmware/services/lib_coll.c \
  firmware/services/lib_io.c \
  firmware/services/lib_sort.c \
  firmware/services/lib_scan.c \
  firmware/services/lib_dir.c \
  firmware/services/lib_build.c \
  firmware/services/lib_idx.c \
  firmware/services/lib_fsx.c \
  firmware/services/lib_job.c \
  firmware/services/lib_m3u.c \
  firmware/services/lib_tags.c \
  firmware/services/lyrics.c \
  firmware/ui/np_extra.c \
  firmware/ui/spectrum.c \
  firmware/ui/idle.c \
  firmware/ui/kids.c \
  firmware/audio/rg_read.c \
  firmware/services/tags_rg.c \
  firmware/drivers/rtc_pcf8563.c \
  firmware/services/clock_set.c \
  firmware/services/wallclock.c \
  firmware/services/lib_plat.c

# Theme module (same set as $(THEME_SRCS) in firmware/theme/theme.mk).
AP_THEME_SRCS := \
  firmware/theme/theme.c \
  firmware/theme/themes_builtin.c \
  firmware/theme/theme_store.c \
  firmware/theme/theme_file.c

# Freestanding libc, build-from-source (same set as $(LIBC_SRCS) in
# firmware/libc/libc.mk -- listed explicitly so this fragment is standalone).
AP_LIBC_SRCS := \
  firmware/libc/mem.c \
  firmware/libc/str.c \
  firmware/libc/stdio_min.c \
  firmware/libc/udiv64.c
# (udiv64.c: core A's only, its 64-bit division in place of libgcc's 754-byte one)
# (libc/math_min.c: nothing on core A calls it until the EQ is built; core A's code space is full)

# Player module (audio path): linked from milestone 2a. Includes the
# target IPC backend (ipc_b_target.c) and the codecs — one file per codec
# under player/codecs/ (self-describing descriptors + registry), vendored
# minimp3/dr_flac are header-included by their adapter TUs.
AP_PLAYER_SRCS := \
  firmware/player/player_audio.c \
  firmware/audio/audio.c \
  firmware/audio/mp3_info.c \
  firmware/audio/seek.c \
  firmware/audio/mp4.c \
  firmware/audio/ape_info.c \
  firmware/audio/asf.c \
  firmware/audio/hifi_probe.c

# Every AP link input, milestone 2a (includes clean-road player).
AP_SRCS := \
  $(AP_STARTUP_SRCS) \
  $(AP_UI_SRCS) \
  $(AP_DRIVER_SRCS) \
  $(AP_SERVICE_SRCS) \
  $(AP_THEME_SRCS) \
  $(AP_LIBC_SRCS) \
  $(AP_PLAYER_SRCS)

# ---- include roots (-I) ------------------------------------------------
# firmware/ itself comes first (as in AP_CFLAGS in the Makefile) so
# "drivers/display.h" style includes resolve; the module roots follow.
AP_INCLUDE_DIRS := \
  firmware \
  firmware/libc \
  firmware/drivers \
  firmware/services \
  firmware/player \
  firmware/ui \
  firmware/theme

# ---- flags -------------------------------------------------------------
# The SDK-era warning leniency set (the code began from the vendor SDK), -ffunction-sections /
# -fdata-sections / -fcommon, and the force-included armcc_compat.h (firmware/compat/: armcc
# keywords to GCC, the SDK base types).
AP_ARCH_FLAGS := -mcpu=cortex-m3 -mthumb -mfloat-abi=soft

# Board variant (firmware/drivers/board.h): make BOARD=512m (default) or 8g.
BOARD ?= 512m
BOARD_ID := $(if $(filter 8g,$(BOARD)),1,2)
# REVERSE_LISTS=1: VOL- moves up in lists, VOL+ down (ui/nav.h KEY_LIST_UP)
REVERSE_LISTS ?= 0
# SWAP_VOLUME=1: VOL- raises the volume (and sliders, EQ bands, seeking forward), VOL+ lowers it
# (ui/nav.h KEY_VOL_UP)
SWAP_VOLUME ?= 0
# PROGRAMS=1: a beta build, with Settings > System > Programs (docs/PROGRAMS.md). Off in normal and
# release builds (release/build.sh): the program loader, its API and the USB keyboard are still being
# tested, and nobody should get them by accident.
PROGRAMS ?= 0

AP_CFLAGS := $(AP_ARCH_FLAGS) -Os -Wall \
  -Wno-unused-parameter -Wno-unused-variable \
  -Wno-implicit-function-declaration -Wno-implicit-int \
  -Wno-builtin-declaration-mismatch -Wno-incompatible-pointer-types \
  -Wno-return-mismatch -Wno-int-conversion -Wno-return-type \
  -ffunction-sections -fdata-sections -MMD -MP -fcommon \
  -DRECHORD_AP_BUILD -DBOARD=$(BOARD_ID) -DRECHORD_LISTS_REVERSED=$(REVERSE_LISTS) -DRECHORD_VOLUME_SWAPPED=$(SWAP_VOLUME) \
  -DGILB_PROGRAMS=$(PROGRAMS) \
  $(addprefix -I,$(AP_INCLUDE_DIRS)) \
  -include firmware/compat/armcc_compat.h

# ---- overlays (firmware/services/ovl.h, docs/MEMORY_MAP.md) --------------
# Code for modes the user enters and leaves, loaded on demand into the overlay window. What each
# holds: firmware_ap.ld (its OVERLAY list). AP_OVLS: output section -> module name in the image.
# AP_OVL_WRAP: the overlays' functions resident code calls by name; each call from another object
# reaches a gate (__wrap_<name>, firmware/startup/ap_ovl.c) that loads or checks the overlay.
AP_OVLS := usbdac:ov_dac usbout:ov_uout dev:ov_dev fsw:ov_fsw lib:ov_lib libtag:ov_ltag lwalk:ov_lwalk lbuild:ov_lbld \
  npx:ov_npx viz:ov_viz lay:ov_lay layb:ov_layb prg:ov_prg kids:ov_kids
comma := ,
AP_OVL_WRAP := $(addprefix -Wl$(comma)--wrap=,usb_uac_key \
  usb_out_active usb_out_status usb_out_start usb_out_stop usb_out_poll usb_out_set_format \
  usb_out_stream_start usb_out_stream_stop usb_out_release usb_out_streaming usb_out_pause \
  usb_out_set_volume)

# ---- core A's code budget (tools/ap_size.py, run at every link) -----------
# The build fails with less than AP_MIN_FREE bytes of FW_CODE free: room kept for a fix that must
# be resident (boot, recovery, a driver). Measured over main's last 60 commits (2026-10-15..18):
# resident code grew 96.9 KB, per commit median 880 B, 75th percentile 2552 B, 90th 6956 B; 4 KiB
# lets any ordinary change land and stops a feature-sized one that belongs in an overlay.
# 3 KiB since 2026-11-25 (the user's choice): layouts phase 2 (docs/LAYOUTS.md) draws the header and the
# lists, which every screen shows, so its engine cannot be an overlay; 3 KiB still holds an urgent fix.
AP_MIN_FREE ?= 3072

# Link: no toolchain libc/startup -- the firmware provides its own libc
# sources (AP_LIBC_SRCS); -lgcc supplies the compiler runtime
# (__aeabi_* soft-float helpers), same as link-bb in the Makefile.
# --sort-section=alignment: the input sections in each output section by their alignment, so little padding
# goes between them (core A cleanup item 1, 2026-11-30: +140 B code, +136 B RAM; a link-order change only).
AP_LDFLAGS := $(AP_ARCH_FLAGS) -T $(AP_LDSCRIPT) -Wl,-z,max-page-size=0x1000 \
  -nostartfiles -nostdlib -ffreestanding -Wl,--gc-sections -Wl,--sort-section=alignment $(AP_OVL_WRAP)

AP_LDLIBS := -lgcc
