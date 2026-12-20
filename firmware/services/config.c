/*
 * config.c -- RECHORD.CFG (config.h). The file is rewritten only when its text
 * changes (an FNV-1a hash of what was last read or written).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "fs.h"
#include "log.h"
#include "queue.h"
#include "drivers/clock.h"
#include "theme/theme.h"
#include "services/ovl.h"              /* OVL_TEXT: config_load is the lay overlay's */

config_t g_cfg;

static const char *const k_play[] = { "normal", "shuffle", "repeat_track", "repeat_all" };
static const uint16_t k_screen_off[] = { 10, 30, 60, 300, 0 };
static const uint8_t k_auto_off[] = { 5, 15, 30, 0 };
static const char *const k_usb[] = { "ask", "disk", "dac", "charge" };
static const char *const k_resume[] = { "off", "folder", "track" };
static const char *const k_off_on[] = { "off", "on" };
static const char *const k_dac_charge[] = { "off", "on", "power" };   /* CFG_DAC_* */
static const char *const k_usb_vbus[] = { "port", "gpio2.1" };       /* USB_OUT_SUPPLY_* */
static const char *const k_cpu[] = { "auto", "max" };
/* the panel's pixel path, drivers/panel_io.h PANEL_PATH_* (written only when not auto; auto = dma):
 * "gpio" (the slot of the old measurement option pio2) is the same as "pio", the GPIO bus */
static const char *const k_display[] = { "pio", "vop", "dma", "gpio", "auto" };
static const char *const k_hifi[] = { "auto", "off", "verify" };      /* AS_HIFI_* */
static const char *const k_cpu_b[] = { "96", "auto", "stock" };       /* CFG_CPU_B_* */
const char *const g_eq_names[9] = { "Off", "Retro", "Bass", "Heavy", "Pop", "Jazz", "Unique", "Custom", "Headphone" };
static const char *const k_libdata[] = { "sd", "internal" };          /* LIB_DATA_* (library) */
static const char *const k_rg[] = { "off", "track", "album" };        /* replaygain= */
static const char *const k_vkey[] = { "vol+", "vol-" };               /* list_up=, volume_up= */
static const char *const k_clock[] = { "12", "24", "off" };           /* clock= (CFG_CLOCK_*) */
static const char *const k_grid[] = { "year", "name" };               /* album_grid= */
static const char *const k_look[] = { "modern", "retro" };            /* look= */

static uint32_t s_hash, s_save_at;
static int s_idle_only;              /* the save waiting is the volume's alone: not while playing */

static int s_ready;                  /* settings loaded or defaulted: only then may they be written */

void config_defaults(void)
{
    g_cfg.play = Q_NORMAL;
    g_cfg.brightness = 8;
    g_cfg.screen_off = 1;                    /* 30 s */
    g_cfg.auto_off = 1;                      /* 15 min */
    g_cfg.usb = CFG_USB_ASK;
    g_cfg.resume = CFG_RESUME_FOLDER;
    g_cfg.strip = 0;
    g_cfg.idle = 1;
    g_cfg.kids_vol_max = -20;
    g_cfg.kids_saver_off = 5;
    g_cfg.keys_list = RECHORD_LISTS_REVERSED;   /* (make REVERSE_LISTS=, SWAP_VOLUME=) */
    g_cfg.keys_vol = RECHORD_VOLUME_SWAPPED;
    g_cfg.tags = 1;
    g_cfg.cpu = 0;
    g_cfg.dac_mhz = 50;                      /* the DAC needs ~7-12 % of it (QEMU profile) */
    g_cfg.dac_charge = CFG_DAC_BATTERY;
    g_cfg.usb_out = 0;                       /* until the board's VBUS supply is known (USB-C probe) */
    g_cfg.usb_vbus = 0;
    g_cfg.usb_out_ma = 500;      /* stock's default: the phone's battery is not the player's charger */
    g_cfg.bt = 0;
    g_cfg.bt_volume = CFG_BT_VOLUME_UNSET;
    g_cfg.bt_fixed = 1;                      /* (off: the player's volume) */
    g_cfg.display = CFG_DISPLAY_AUTO;
    g_cfg.hifi = 0;                          /* auto */
    g_cfg.cpu_b = CFG_CPU_B_AUTO;            /* the FLAC point for the tracks that need it (services/cpuclk.h;
                                                at 96 MHz 24/192 FLAC stuttered on the 512 MB board, 2026-11-28) */
    g_cfg.theme = 0;                         /* Classic */
    g_cfg.retro_theme = 0;                   /* LCD (Look: Retro's own list) */
    g_cfg.layout[0][0] = g_cfg.layout[1][0] = 0;   /* Built-in */
    g_cfg.eq = 0;                            /* Off, Custom flat */
    g_cfg.eq_file[0] = 0;
    g_cfg.rg = 0;                            /* ReplayGain off */
    g_cfg.clock = CFG_CLOCK_12;
    memset(g_cfg.eq_gain, 0, sizeof g_cfg.eq_gain);
}

void config_reset(void)
{
    s_ready = 1;
    memset(&g_cfg, 0, sizeof g_cfg);
    config_defaults();
    g_cfg.volume = -40;
}

uint32_t config_screen_off_s(void) { return k_screen_off[g_cfg.screen_off % 5u]; }
uint32_t config_auto_off_min(void) { return k_auto_off[g_cfg.auto_off % 4u]; }

static int pick(const char *v, const char *const *opts, int n)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(v, opts[i]))
            return i;
    return -1;
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

OVL_TEXT(lay) static void set(const char *k, const char *v)
{
    int i;

    if (!strcmp(k, "play") && (i = pick(v, k_play, 4)) >= 0)
        g_cfg.play = (uint8_t)i;
    else if (!strcmp(k, "brightness") && (i = atoi(v)) >= 1 && i <= 8)
        g_cfg.brightness = (uint8_t)i;
    else if (!strcmp(k, "screen_off")) {
        int s = !strcmp(v, "never") ? 0 : atoi(v);

        for (i = 0; i < 5; i++)
            if (k_screen_off[i] == s && (s || !strcmp(v, "never") || !strcmp(v, "0")))
                g_cfg.screen_off = (uint8_t)i;
    } else if (!strcmp(k, "auto_off")) {
        int m = !strcmp(v, "never") ? 0 : atoi(v);

        for (i = 0; i < 4; i++)
            if (k_auto_off[i] == m && (m || !strcmp(v, "never") || !strcmp(v, "0")))
                g_cfg.auto_off = (uint8_t)i;
    } else if (!strcmp(k, "usb") && (i = pick(v, k_usb, 4)) >= 0)
        g_cfg.usb = (uint8_t)i;
    else if (!strcmp(k, "resume") && (i = pick(v, k_resume, 3)) >= 0)
        g_cfg.resume = (uint8_t)i;
    else if (!strcmp(k, "strip") && (i = pick(v, k_off_on, 2)) >= 0)
        g_cfg.strip = (uint8_t)i;
    else if (!strcmp(k, "idle") && (i = pick(v, k_off_on, 2)) >= 0)
        g_cfg.idle = (uint8_t)i;
    else if (!strcmp(k, "kids") && (i = pick(v, k_off_on, 2)) >= 0)
        g_cfg.kids = (uint8_t)i;
    else if (!strcmp(k, "kids_vol_max") && (v[0] == '-' || (v[0] >= '0' && v[0] <= '9')) && (i = atoi(v)) >= -90 && i <= 0)
        g_cfg.kids_vol_max = (int8_t)i;
    else if (!strcmp(k, "kids_saver_off") && (i = atoi(v)) >= 0 && i <= 240)
        g_cfg.kids_saver_off = (uint8_t)i;
    else if (!strcmp(k, "list_up") && (i = pick(v, k_vkey, 2)) >= 0)
        g_cfg.keys_list = (uint8_t)i;
    else if (!strcmp(k, "volume_up") && (i = pick(v, k_vkey, 2)) >= 0)
        g_cfg.keys_vol = (uint8_t)i;
    else if (!strcmp(k, "tags") && (i = pick(v, k_off_on, 2)) >= 0)
        g_cfg.tags = (uint8_t)i;
    else if (!strcmp(k, "cpu") && (i = pick(v, k_cpu, 2)) >= 0)
        g_cfg.cpu = (uint8_t)i;
    else if (!strcmp(k, "theme") && (i = theme_index_look(0, v)) >= 0)
        g_cfg.theme = (uint8_t)i;
    else if (!strcmp(k, "retro_theme") && (i = theme_index_look(1, v)) >= 0)
        g_cfg.retro_theme = (uint8_t)i;
    else if (!strcmp(k, "layout") || !strcmp(k, "retro_layout"))
        snprintf(g_cfg.layout[k[0] == 'r'], sizeof g_cfg.layout[0], "%s", v);
    else if (!strcmp(k, "display") && (i = pick(v, k_display, 5)) >= 0)
        g_cfg.display = (uint8_t)i;
    else if (!strcmp(k, "hifi") && (i = pick(v, k_hifi, 3)) >= 0)
        g_cfg.hifi = (uint8_t)i;
    else if (!strcmp(k, "cpu_b") && (i = pick(v, k_cpu_b, 3)) >= 0)
        g_cfg.cpu_b = (uint8_t)i;
    else if (!strcmp(k, "eq") && (i = pick(v, g_eq_names, 9)) >= 0)
        g_cfg.eq = (uint8_t)i;
    else if (!strcmp(k, "eq_file"))
        snprintf(g_cfg.eq_file, sizeof g_cfg.eq_file, "%s", v);
    else if (!strcmp(k, "eq_gains")) {     /* up to 10, comma-separated (core B and the editor take
                                            * -12..12 only: coreb/eq_design.c, ui/eq_page.c) */
        for (i = 0; i < 10 && *v; i++) {
            g_cfg.eq_gain[i] = (int8_t)atoi(v);
            while (*v && *v++ != ',')
                ;
        }
    }
    else if (!strcmp(k, "libdata") && (i = pick(v, k_libdata, 2)) >= 0)    /* library */
        g_cfg.libdata = (uint8_t)i;
    else if (!strcmp(k, "replaygain") && (i = pick(v, k_rg, 3)) >= 0)
        g_cfg.rg = (uint8_t)i;
    else if (!strcmp(k, "clock") && (i = pick(v, k_clock, 3)) >= 0)
        g_cfg.clock = (uint8_t)i;
    else if (!strcmp(k, "look") && (i = pick(v, k_look, 2)) >= 0)
        g_cfg.look = (uint8_t)i;
    else if (!strcmp(k, "album_grid") && (i = pick(v, k_grid, 2)) >= 0)
        g_cfg.grid = (uint8_t)i;
    else if (!strcmp(k, "usb_out") && (i = pick(v, k_off_on, 2)) >= 0)
        g_cfg.usb_out = (uint8_t)i;
    else if (!strcmp(k, "usb_out_ma") && (i = atoi(v)) >= 100 && i <= 500)
        g_cfg.usb_out_ma = (uint16_t)i;
    else if (!strcmp(k, "usb_vbus") && (i = pick(v, k_usb_vbus, 2)) >= 0)
        g_cfg.usb_vbus = (uint8_t)i;
    else if (!strcmp(k, "dac_charge") && (i = pick(v, k_dac_charge, 3)) >= 0)
        g_cfg.dac_charge = (uint8_t)i;
    else if (!strcmp(k, "dac_mhz") && ((i = atoi(v)) == 50 || i == 100 || i == 200))
        g_cfg.dac_mhz = (uint8_t)i;
    else if (!strcmp(k, "volume")) {
        if (!strcmp(v, "mute"))
            g_cfg.volume = CFG_VOLUME_MUTE;
        else if ((v[0] == '-' || (v[0] >= '0' && v[0] <= '9')) && (i = atoi(v)) >= -90 && i <= 0)
            g_cfg.volume = (int16_t)i;
    } else if (!strcmp(k, "bt") && (i = pick(v, k_off_on, 2)) >= 0)
        g_cfg.bt = (uint8_t)i;
    else if (!strcmp(k, "bt_volume") && (v[0] == '-' || (v[0] >= '0' && v[0] <= '9')) &&
             (i = atoi(v)) >= -90 && i <= 0)
        g_cfg.bt_volume = (int16_t)i;
    else if (!strcmp(k, "bt_fixed") && (!strcmp(v, "-6") || !strcmp(v, "0")))
        g_cfg.bt_fixed = (int8_t)atoi(v);
    else if (!strcmp(k, "bt_mac")) {
        uint8_t m[6];

        for (i = 0; i < 6; i++) {           /* "AA:BB:CC:DD:EE:FF" (the libc's strtoul is decimal only) */
            int hi = hexval(v[i * 3]), lo = hi < 0 ? -1 : hexval(v[i * 3 + 1]);

            if (lo < 0 || (i < 5 && v[i * 3 + 2] != ':'))
                break;
            m[i] = (uint8_t)(hi << 4 | lo);
        }
        if (i == 6 && !v[17]) {
            memcpy(g_cfg.bt_mac, m, sizeof m);
            g_cfg.bt_paired = 1;
        }
    } else if (!strcmp(k, "bt_name"))
        snprintf(g_cfg.bt_name, sizeof g_cfg.bt_name, "%s", v);
    else if (!strcmp(k, "browse"))
        snprintf(g_cfg.browse, sizeof g_cfg.browse, "%s", v);
    else if (!strcmp(k, "cursor"))
        g_cfg.cursor = (uint16_t)atoi(v);
    else if (!strcmp(k, "track"))
        snprintf(g_cfg.track, sizeof g_cfg.track, "%s", v);
}

static uint32_t fnv(const char *s, unsigned long n)
{
    uint32_t h = 2166136261u;

    while (n--)
        h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

/* key=value lines into g_cfg (# comments; \r\n or \n). look_only: only the Look's keys (GILB/LOOK.TXT). */
OVL_TEXT(lay) static void apply_text(char *text, int look_only)
{
    char *p, *e;

    for (p = text; *p; p = e) {
        char *eq, *nl = strchr(p, '\n');

        e = nl ? nl + 1 : p + strlen(p);
        if (nl) {
            *nl = 0;
            if (nl > p && nl[-1] == '\r')
                nl[-1] = 0;
        }
        if (*p == '#' || !(eq = strchr(p, '=')))
            continue;
        *eq = 0;
        if (!look_only || !strcmp(p, "look") || !strcmp(p, "theme") || !strcmp(p, "retro_theme") ||
            !strcmp(p, "layout") || !strcmp(p, "retro_layout"))
            set(p, eq + 1);
    }
}

/* In the lay overlay (resident code is short, 2026-11-25): read at boot and after a USB disk session,
 * through ap_config_load (startup/ap_ovl.c); saving stays resident. */
OVL_TEXT(lay) int config_load(void)
{
    s_ready = 1;
    char text[1024];
    fs_file_t *f;
    long n;

    config_reset();
    f = fs_open_read(CONFIG_PATH);
    if (!f)
        return -1;
    n = fs_read(f, text, sizeof text - 1);
    fs_close(f);
    if (n < 0)
        return -2;
    text[n] = 0;
    s_hash = fnv(text, (unsigned long)n);
    apply_text(text, 0);
    return 0;
}

/* GILB/LOOK.TXT (2026-12-01): what GILB's Land selects after it installs a bundle. A web page may not
 * write GILB.CFG (Chrome's File System Access refuses that name: the user's test, "Name is not allowed"),
 * so the site writes this .txt instead: look=, theme=, retro_theme=, layout=, retro_layout= lines (no other
 * key is taken). Read after a USB disk session, once the theme lists are read again (F2, startup/ap_ui.c),
 * then deleted. 1 when it was there (the caller applies the theme and saves GILB.CFG), else 0. */
OVL_TEXT(lay) int config_look_file(void)
{
    char text[256];
    fs_file_t *f = fs_open_read(LOOK_PATH);
    long n;

    if (!f)
        return 0;
    n = fs_read(f, text, sizeof text - 1);
    fs_close(f);
    text[n > 0 ? n : 0] = 0;
    apply_text(text, 1);
    (void)fs_remove(LOOK_PATH);
    return 1;
}

/* 1 when the file's text is not what we last read or wrote (its own frame: config_load's 1 KiB
 * buffer is not on the stack at the same time) */
static int file_changed(void)
{
    char text[1024];
    fs_file_t *f = fs_open_read(CONFIG_PATH);
    long n;

    if (!f)
        return s_hash != 0;               /* (deleted on the PC: the defaults, as at a boot) */
    n = fs_read(f, text, sizeof text - 1);
    fs_close(f);
    return n >= 0 && fnv(text, (unsigned long)n) != s_hash;
}

/* After a USB disk session the PC may have edited the file; our copy in RAM would overwrite that
 * edit at the next save (device 2026-10-18: a hifi= line added on the PC was gone at power-off,
 * "cfg: saved (448 B)"). So the file wins: read it again. */
int config_reload_if_changed(void)
{
    if (!s_ready || !file_changed())
        return 0;
    ap_config_load();
    s_save_at = 0;                        /* (a save asked for before the session: the file is newer) */
    return 1;
}

static int text_of(char *t, unsigned long cap)
{
    char so[8], ao[8], vol[8], bt[96];
    const uint8_t *m = g_cfg.bt_mac;
    int n;

    if (k_screen_off[g_cfg.screen_off % 5u])
        snprintf(so, sizeof so, "%u", k_screen_off[g_cfg.screen_off % 5u]);
    else
        snprintf(so, sizeof so, "never");
    if (k_auto_off[g_cfg.auto_off % 4u])
        snprintf(ao, sizeof ao, "%u", k_auto_off[g_cfg.auto_off % 4u]);
    else
        snprintf(ao, sizeof ao, "never");
    if (g_cfg.volume == CFG_VOLUME_MUTE)
        snprintf(vol, sizeof vol, "mute");
    else
        snprintf(vol, sizeof vol, "%d", g_cfg.volume);
    if (g_cfg.bt_paired)
        snprintf(bt, sizeof bt, "bt_mac=%02X:%02X:%02X:%02X:%02X:%02X\nbt_name=%s\n",
                 m[0], m[1], m[2], m[3], m[4], m[5], g_cfg.bt_name);
    else
        bt[0] = 0;
    n = snprintf(t, cap,
                    "# GILB settings 2: key=value\n"   /* (2: themes listed again after a USB session, F2:
                                                          * GILB's Land may then set theme= too) */
                    "play=%s\nbrightness=%u\nscreen_off=%s\nauto_off=%s\nusb=%s\nresume=%s\nstrip=%s\nidle=%s\nkids=%s\nkids_vol_max=%d\nkids_saver_off=%u\n"
                    "list_up=%s\nvolume_up=%s\n"
                    "tags=%s\ncpu=%s\ndac_mhz=%u\ndac_charge=%s\nusb_out=%s\nusb_vbus=%s\nusb_out_ma=%u\nvolume=%s\n"
                    "# where the browser and the player were\nbrowse=%s\ncursor=%u\n%s%s%s",
                    k_play[g_cfg.play % 4u], g_cfg.brightness, so, ao, k_usb[g_cfg.usb % 4u],
                    k_resume[g_cfg.resume % 3u], k_off_on[g_cfg.strip & 1u], k_off_on[g_cfg.idle & 1u], k_off_on[g_cfg.kids & 1u], g_cfg.kids_vol_max, g_cfg.kids_saver_off,
                    k_vkey[g_cfg.keys_list & 1u], k_vkey[g_cfg.keys_vol & 1u], k_off_on[g_cfg.tags & 1u],
                    k_cpu[g_cfg.cpu & 1u], g_cfg.dac_mhz, k_dac_charge[g_cfg.dac_charge % 3u],
                    k_off_on[g_cfg.usb_out & 1u], k_usb_vbus[g_cfg.usb_vbus & 1u], g_cfg.usb_out_ma, vol, g_cfg.browse, g_cfg.cursor,
                    g_cfg.track[0] ? "track=" : "", g_cfg.track, g_cfg.track[0] ? "\n" : "");
    if (n < 0 || (unsigned long)n >= cap)
        return n;
    if (g_cfg.display != CFG_DISPLAY_AUTO && g_cfg.display < 5u) {
        int d = snprintf(t + n, cap - (unsigned long)n, "display=%s\n", k_display[g_cfg.display]);

        if (d < 0 || (unsigned long)(n + d) >= cap)
            return n + d;
        n += d;
    }
    if (g_cfg.hifi && g_cfg.hifi < 3u) {            /* (written only when not auto) */
        int d = snprintf(t + n, cap - (unsigned long)n, "hifi=%s\n", k_hifi[g_cfg.hifi]);

        if (d < 0 || (unsigned long)(n + d) >= cap)
            return n + d;
        n += d;
    }
    if (g_cfg.cpu_b != CFG_CPU_B_AUTO && g_cfg.cpu_b < 3u) {   /* (written only when not auto) */
        int d = snprintf(t + n, cap - (unsigned long)n, "cpu_b=%s\n", k_cpu_b[g_cfg.cpu_b]);

        if (d < 0 || (unsigned long)(n + d) >= cap)
            return n + d;
        n += d;
    }
    n += snprintf(t + n, cap - (unsigned long)n, "replaygain=%s\nclock=%s\nalbum_grid=%s\nlook=%s\neq=%s\neq_file=%s\neq_gains=",
                  k_rg[g_cfg.rg % 3u], k_clock[g_cfg.clock % 3u], k_grid[g_cfg.grid & 1u], k_look[g_cfg.look & 1u],
                  g_eq_names[g_cfg.eq < 9u ? g_cfg.eq : 0u], g_cfg.eq_file);
    for (int k = 0; k < 10; k++)                    /* (40 B at most: the text stays far below cap) */
        n += snprintf(t + n, cap - (unsigned long)n, "%d,", g_cfg.eq_gain[k]);
    t[n - 1] = '\n';                                /* (the last comma) */
    if (g_cfg.libdata == 1u) {                      /* library: written only when not sd */
        int d = snprintf(t + n, cap - (unsigned long)n, "libdata=%s\n", k_libdata[1]);

        if (d < 0 || (unsigned long)(n + d) >= cap)
            return n + d;
        n += d;
    }
    if (g_cfg.theme && theme_name_look(0, g_cfg.theme)) {   /* (written only when not Classic) */
        int d = snprintf(t + n, cap - (unsigned long)n, "theme=%s\n", theme_name_look(0, g_cfg.theme));

        if (d < 0 || (unsigned long)(n + d) >= cap)
            return n + d;
        n += d;
    }
    for (int l = 0; l < 2; l++)
        if (g_cfg.layout[l][0]) {        /* (only when not Built-in) */
            int d = snprintf(t + n, cap - (unsigned long)n, "%slayout=%s\n", l ? "retro_" : "", g_cfg.layout[l]);

            if (d < 0 || (unsigned long)(n + d) >= cap)
                return n + d;
            n += d;
        }
    if (g_cfg.retro_theme && theme_name_look(1, g_cfg.retro_theme)) {   /* (only when not LCD) */
        int d = snprintf(t + n, cap - (unsigned long)n, "retro_theme=%s\n", theme_name_look(1, g_cfg.retro_theme));

        if (d < 0 || (unsigned long)(n + d) >= cap)
            return n + d;
        n += d;
    }
    if (g_cfg.bt_fixed <= 0) {           /* (only when on) */
        int d = snprintf(t + n, cap - (unsigned long)n, "bt_fixed=%d\n", g_cfg.bt_fixed);

        if (d < 0 || (unsigned long)(n + d) >= cap)
            return n + d;
        n += d;
    }
    if (g_cfg.bt_volume == CFG_BT_VOLUME_UNSET)
        return n + snprintf(t + n, cap - (unsigned long)n, "bt=%s\n%s", k_off_on[g_cfg.bt & 1u], bt);
    return n + snprintf(t + n, cap - (unsigned long)n, "bt=%s\nbt_volume=%d\n%s", k_off_on[g_cfg.bt & 1u],
                        g_cfg.bt_volume, bt);
}

int config_save(void)
{
    if (!s_ready)
        return -1;                       /* (recovery, before config_load(): never clobber the file) */
    char t[1024];
    int n = text_of(t, sizeof t);
    uint32_t h;
    fs_file_t *f;
    long w;

    s_save_at = 0;
    if (n < 0 || n >= (int)sizeof t)
        return -1;
    h = fnv(t, (unsigned long)n);
    if (h == s_hash)
        return 0;                            /* unchanged: no eMMC write */
    f = fs_open_write(CONFIG_PATH);
    if (!f)
        return -2;
    w = fs_write(f, t, (unsigned long)n);
    if (fs_close(f) != 0 || w != n) {
        log_printf("cfg: save failed (%ld)", w);
        return -3;
    }
    s_hash = h;
    log_printf("cfg: saved (%d B)", n);
    return 0;
}

void config_save_idle(void)
{
    int pending = s_save_at && !s_idle_only;

    config_save_later();
    s_idle_only = !pending;
}

void config_save_later(void)
{
    s_idle_only = 0;
    s_save_at = time_ms() + 5000u;
    if (!s_save_at)
        s_save_at = 1;
}

void config_poll(int defer)
{
    if (s_save_at && (!defer || !s_idle_only) && (int32_t)(time_ms() - s_save_at) >= 0)
        config_save();
}

int config_save_due(void)
{
    return s_save_at != 0;
}
