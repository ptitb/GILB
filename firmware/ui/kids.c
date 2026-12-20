/*
 * kids.c -- the kids mode's screen (docs: KINDERMODUS.md): mostly pictures, a little text, a child browses
 * with the buttons. The card carousel: every folder of /Internal/KAARTEN is a card, its cover112.rgb the
 * picture and the folder's name under the selected one; BACK and MENU step to the previous and the next
 * card. No cards: a dashed card outline with a plus sign. PLAY starts the selected card and opens the
 * card screen (the cover left; right of it the card name, the track title, "x / y" and a dot per track;
 * the progress bar and both times under; BACK / MENU step the track, PLAY pauses, BACK held goes back).
 * The volume keys work on both screens: a band of ten steps for 2 s; the cap is player_volume_cap's.
 * The screensaver: when the screen would go off (no key for the screen-off time) the screen stays on, dimmed
 * to the lowest backlight, and shows what plays (cover, card, title, a progress line, the time) or, when
 * nothing plays and the time is known, a big clock; it is drawn again only when the track, play / pause, the
 * battery step or the minute changes, and the first key only brings the card screen back. kids_saver_off
 * minutes later (1 when paused) the screen goes off for real (services/power.c). Power off shows the moon
 * (kids_off), after the empty battery when the battery is the reason.
 * In the kids overlay (OVL_TEXT tags: the file stays link-time optimised), through
 * startup/ap_ovl.c's gates ap_kids_draw / ap_kids_key / ap_kids_tick. The mode itself (g_kids) is
 * ui/nav.c's.
 *
 * State: the statics below are resident RAM (an overlay's .bss is), so they survive the window being
 * reused; the card list is not kept: it is dirlist's listing, read again when it is not ours or the
 * disk may have changed (s_ok, s_gen).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "audio/audio.h"
#include "drivers/clock.h"
#include "drivers/bt_jieli.h"
#include "drivers/board.h"
#include "drivers/display.h"
#include "services/config.h"
#include "services/dirlist.h"
#include "services/fs.h"
#include "services/input.h"
#include "services/log.h"
#include "player.h"
#include "services/ovl.h"
#include "services/power.h"
#include "services/wallclock.h"
#include "services/queue.h"
#include "services/tags.h"
#include "theme/theme.h"
#include "ui/frame.h"
#include "ui/nav.h"
#include "ui/ui.h"
#include "ui/seg.h"

#define CARD_X 104
#define CARD_Y 20                        /* the empty card's */
#define CAR_Y 17                         /* the carousel's cards */
#define NAME_Y 134                       /* the card name under the selected one: its box's top */
#define CARD_S 112                       /* the card is square */
#define DASH_ON 8
#define DASH_PERIOD 14
#define LINE 2
#define PARENT_EXIT_MS 3000u
#define CARDS_DIR "/Internal/KAARTEN"
#define COVER_NAME "cover112.rgb"
#define MAX_CARDS 24
#define DIM_A 11                         /* a dimmed card: 11/32 (35 %) card, the rest background */
#define DOT_Y 159
#define DOT_H 6
#define SCREEN_X 12                      /* the card screen's cover */
#define SCREEN_Y 12
#define COL_X 136                        /* its text column */
#define COL_W 172
#define NAME_W 148                       /* the card name's: it ends before the battery icon */
#define TDOT_Y 108                       /* its track dots (the current one 2 px higher), or the bar (110) */
#define PROG_X 12
#define PROG_Y 138
#define PROG_W 296
#define PROG_H 4
#define TIME_Y 147                       /* the times' boxes' top */
#define BAND_Y 136                       /* what a second changes: the bar and the times */
#define MAX_DOTS 12
#define VOL_Y 128                        /* the volume band: y 128..169, ten 14 x 12 steps */
#define VOL_MS 2000u
#define VOL_LOW (-60)                    /* the bottom of Now Playing's volume bar */
#define BAT_X 289                        /* the battery icon: 23 x 10 at the top right */
#define BAT_Y 5
#define BAR_H 20                         /* the parent exit's bar (the header's rows) */
#define OV_HEADPHONES 1                  /* the full-screen moments (s_ovk) */
#define OV_CHARGING 2
#define OV_SHAKE 3

int ap_cable(void);                      /* startup/ap_ui.c: a cable is in */
extern const page_t pg_cable;            /* ui/screens.c: the USB question */

static uint8_t s_n;                      /* cards */
static uint8_t s_sel;                    /* the card in the middle */
static uint8_t s_gen;                    /* g_dl_gen of our listing */
static uint8_t s_ok;                     /* the listing is of KAARTEN (0: scan it) */
static uint8_t s_bar;                    /* the exit bar's fill, in 100 ms steps */
static uint8_t s_card;                   /* the card screen is up (else the carousel) */
static uint16_t s_prog;                  /* the progress bar's fill, px */
static uint16_t s_sec;                   /* the elapsed seconds the screen shows */
static uint16_t s_dur;                   /* the length of the track last played, s (the player forgets it when the card ends) */
static uint32_t s_vol_at;                /* the volume band is up since (time_stamp), 0 = off */
static uint32_t s_vol_t;                 /* the last VOL press (ev->t_ms) and the volume before it, for the chord */
static int16_t s_vol_was;
static uint8_t s_bat;                    /* the battery icon as drawn: segments - 1 | cable << 2 */
static uint16_t s_sig;                   /* what the screen shows of the player: state and track (kids_tick) */
static uint8_t s_sv;                     /* the saver: bit 0 showing, bit 1 its waking key is still down (eaten) */
static uint32_t s_ssig;                  /* what it shows: state, track, battery step, minute */
static uint32_t s_known, s_empty;        /* per card: looked at for songs / has none (read again with the listing) */
static uint32_t s_at;                    /* the moment s_ovk began */
static uint32_t s_jk_at;                 /* the headphones were last seen in */
static uint8_t s_ovk, s_ovs;             /* the moment on screen (0 none) and the step it shows */
static uint8_t s_pst, s_vb;              /* the player state and the cable as the last tick saw them */
static uint8_t s_found;                  /* card_audio's: a song was seen */

/* A dashed line of len px along x (horizontal) or y, LINE px thick. */
OVL_TEXT(kids) static void dashed(int x, int y, int len, int horizontal, uint16_t c)
{
    for (int o = 0; o < len; o += DASH_PERIOD) {
        int n = len - o < DASH_ON ? len - o : DASH_ON;

        if (horizontal)
            ui_fill(x + o, y, n, LINE, c);
        else
            ui_fill(x, y + o, LINE, n, c);
    }
}

/* One line of text, its box's top at y, cut with "..." to w px. Retro: the pixel font when it has the
 * glyphs (as the other screens), else f. */
OVL_TEXT(kids) static void label(const font_t *f, int x, int y, int w, int align, const char *s, uint16_t c)
{
    int base;

    f = look_font(s, f);
    base = y + text_base(f);
    ui_text(f, x, base, w, align, s, c, base - text_ink_up(f) - 1, base + text_ink_down(f) + 1);
}

/* A 4 px high bar of w px with its corners rounded off. */
OVL_TEXT(kids) static void pill(int x, int y, int w, uint16_t c)
{
    ui_fill(x + 1, y, w - 2, PROG_H, c);
    ui_fill(x, y + 1, w, PROG_H - 2, c);
}

/* ---- the battery ------------------------------------------------------------------------------ */

/* The lightning bolt: per row the first and last column of its 6 x 9 shape. */
static const uint8_t k_bolt[9][2] OVL_RODATA(kids) = { {3, 5}, {2, 4}, {1, 3}, {0, 5}, {0, 5}, {2, 4}, {1, 3}, {0, 2}, {0, 1} };

/* What the icon shows: segments - 1 (70 % and up 3, 30 % and up 2, else 1) | cable (vbus: charging or full) << 2. */
OVL_TEXT(kids) static uint8_t bat_state(void)
{
    const power_battery_t *b = power_battery();

    return (uint8_t)((b->pct10 >= 700 ? 2 : b->pct10 >= 300 ? 1 : 0) | (b->vbus ? 4 : 0));
}

OVL_TEXT(kids) static void bat_draw(void)
{
    int segs = (s_bat & 3) + 1, cable = s_bat >> 2;
    uint16_t c = cable ? T->success : segs == 1 ? T->danger : T->text_dim;
    int x = BAT_X, y = BAT_Y;

    ui_fill(x + 1, y, 18, 1, c);                       /* the 20 x 10 body, 1 px, corners cut */
    ui_fill(x + 1, y + 9, 18, 1, c);
    ui_fill(x, y + 1, 1, 8, c);
    ui_fill(x + 19, y + 1, 1, 8, c);
    ui_fill(x + 21, y + 3, 2, 4, c);                   /* the tip */
    for (int i = 0; i < segs; i++)
        ui_fill(x + 3 + 5 * i, y + 3, 4, 4, c);
    if (!cable)
        return;
    for (int pass = 0; pass < 2; pass++) {             /* the bolt: its shape in the background 8 times round, then in colour */
        for (int d = 0; d < (pass ? 1 : 9); d++) {
            int ox = pass ? 0 : d % 3 - 1, oy = pass ? 0 : d / 3 - 1;

            for (int r = 0; r < 9; r++)
                ui_fill(x + 7 + k_bolt[r][0] + ox, y + r + oy, k_bolt[r][1] - k_bolt[r][0] + 1, 1,
                        pass ? T->success : T->background);
        }
    }
}

/* ---- the cards -------------------------------------------------------------------------------- */

/* A page of the normal UI is on top that kids mode must leave alone: a question (the cable's), the USB
 * disk screen, the USB DAC page. */
OVL_TEXT(kids) static int yields(void)
{
    const page_t *p = nav_top();

    return p && (p->kind == PK_QUESTION || p == g_dac_page || !strcmp(p->name, "usbdisk"));
}

/* The folders of KAARTEN (dirlist: folders first, natural order, hidden ones left out). Read again
 * when the listing is another folder's (the play queue and the browser share it) or the PC had the
 * disk (the USB page is up: not read then, the files are the computer's). */
OVL_TEXT(kids) static void cards_need(void)
{
    const page_t *p = nav_top();
    int n, k = 0;
    uint8_t gen;

    if (p && !strcmp(p->name, "usbdisk"))
        s_ok = 0;
    if (s_ok && s_gen == g_dl_gen)
        return;
    gen = g_dl_gen;
    n = dirlist_load(CARDS_DIR, NULL, 0, NULL);
    g_dl_gen = gen;                      /* (the Folders page under us reads its folder again when this moves,
                                          * which moves it: a loop; it is not shown while kids mode is up) */
    while (k < n && k < MAX_CARDS && dirlist_is_dir(k))
        k++;
    s_n = (uint8_t)k;
    s_gen = g_dl_gen;
    s_ok = 1;
    s_known = s_empty = 0;
    if (s_sel >= s_n)
        s_sel = 0;
    log_printf("kids: %d cards", k);
}

/* RGB565 mixed in all three fields at once: weight a (0..32) of fg, the rest bg. */
OVL_TEXT(kids) static uint16_t blend(uint16_t fg, uint16_t bg, uint32_t a)
{
    uint32_t f = (fg | (uint32_t)fg << 16) & 0x07E0F81Fu, g = (bg | (uint32_t)bg << 16) & 0x07E0F81Fu;
    uint32_t r = (((f - g) * a >> 5) + g) & 0x07E0F81Fu;

    return (uint16_t)(r | r >> 16);
}

/* Radius 8 (cards), 6 (the saver's cover) and 3 (dots): columns a row loses at each end, by its distance
 * from the nearest edge. */
static const uint8_t k_inset8[8] OVL_RODATA(kids) = { 5, 3, 2, 1, 1, 0, 0, 0 };
static const uint8_t k_inset6[6] OVL_RODATA(kids) = { 4, 2, 1, 1, 0, 0 };
static const uint8_t k_inset3[6] OVL_RODATA(kids) = { 2, 1, 0, 0, 1, 2 };
static const uint16_t k_hues[8] OVL_RODATA(kids) = { 0xFB0C, 0xFCE8, 0xFE87, 0x4E4C, 0x2636, 0x44DF, 0xA37F, 0xFB56 };

/* The "no cover" tile's pixel (sz px square): the card's colour with a white disc (diameter sz / 2) at 25 %. */
OVL_TEXT(kids) static uint16_t tile_px(int lx, int ly, uint16_t col, int sz)
{
    int dx = 2 * lx - (sz - 1), dy = 2 * ly - (sz - 1);

    return dx * dx + dy * dy <= sz * sz / 4 ? blend(0xFFFF, col, 8) : col;
}

#define ROWS_AT_ONCE 8                   /* a band's cover rows read in two goes (1.8 KB of stack) */

/* One card: arg = card index | dim << 5 | paused << 6 | (x + 64) << 7 | small << 16 (the saver's 56 px cover:
 * cover56.rgb, radius 6). Its cover112.rgb is streamed from the file as
 * each band is drawn (no picture in RAM; as ui/nav.c's album grid); a folder without a usable one gets
 * the tile. Corners in the background colour; dimmed: mixed toward it; paused: 45 % black over it.
 * The box's top is the card's (the carousel and the card screen differ). If the listing is not ours any
 * more (the play queue read a folder meanwhile) nothing is drawn: kids_tick redraws. */
OVL_TEXT(kids) static void card_band(const display_band_t *b)
{
    uint16_t rows[ROWS_AT_ONCE * CARD_S];
    int idx = (int)(b->arg & 31u), dim = (int)(b->arg >> 5 & 1u), paused = (int)(b->arg >> 6 & 1u);
    int x0 = (int)(b->arg >> 7 & 511u) - 64, small = (int)(b->arg >> 16 & 1u);
    int sz = small ? CARD_S / 2 : CARD_S, rad = small ? 6 : 8;
    const uint8_t *tab = small ? k_inset6 : k_inset8;
    uint16_t bg = T->background, col;
    const char *name;
    uint32_t h = 2166136261u;
    char path[160];
    fs_file_t *f;
    int have = 0;                        /* the cover rows of the current go are in rows[] */

    if (s_gen != g_dl_gen)
        return;
    name = dirlist_name(idx);
    for (const char *c = name; *c; c++)
        h = (h ^ (uint8_t)*c) * 16777619u;
    col = k_hues[h >> 16 & 7u];
    snprintf(path, sizeof path, CARDS_DIR "/%s/%s", name, small ? "cover56.rgb" : COVER_NAME);
    f = fs_open_read(path);
    if (f && (fs_file_size(f) != sz * sz * 2 || fs_seek(f, (long)(b->ya - b->y0) * sz * 2) < 0)) {
        fs_close(f);
        f = NULL;
    }
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int ly = y - b->y0, r = ly < rad ? ly : ly >= sz - rad ? sz - 1 - ly : rad;
        int inset = r < rad ? tab[r] : 0;
        const uint16_t *src = NULL;

        if (f && (y - b->ya) % ROWS_AT_ONCE == 0) {
            int n = b->yb - y + 1 < ROWS_AT_ONCE ? b->yb - y + 1 : ROWS_AT_ONCE;

            have = fs_read(f, rows, (unsigned long)n * sz * 2u) == (long)n * sz * 2;
        }
        if (f && have)
            src = rows + (y - b->ya) % ROWS_AT_ONCE * sz;
        for (int x = b->cx0; x <= b->cx1; x++) {
            int lx = x - x0;
            uint16_t p;

            if (lx < inset || lx >= sz - inset) {
                row[x] = bg;
                continue;
            }
            p = src ? src[lx] : tile_px(lx, ly, col, sz);
            row[x] = dim ? blend(p, bg, DIM_A) : paused ? blend(p, 0, 18) : p;
        }
    }
    if (f)
        fs_close(f);
}

OVL_TEXT(kids) static void card_at(int idx, int x, int y, int dim, int paused)
{
    display_custom(x, y, x + CARD_S - 1, y + CARD_S - 1, card_band,
                   (uint32_t)idx | (uint32_t)dim << 5 | (uint32_t)paused << 6 | (uint32_t)(x + 64) << 7, 1);
}

/* A disc of diameter d (arg bits 0..6) in accent, with a white play triangle when arg bit 7 is set
 * (9 x 11 on the 24 px badge, 16 x 20 on the 48 px one). Bits 8..9: the colour, 0 accent,
 * 1 text_dim, 2 divider, 3 surface. Outside the disc nothing is written. */
OVL_TEXT(kids) static void disc_band(const display_band_t *b)
{
    int d = (int)(b->arg & 127u), tri = (int)(b->arg >> 7 & 1u), col = (int)(b->arg >> 8 & 3u);
    int big = d > 30, tw = big ? 16 : 9, th = big ? 20 : 11, tx = (d - tw) / 2, ty = (d - th) / 2;
    uint16_t c = col == 0 ? T->accent : col == 1 ? T->text_dim : col == 2 ? T->divider : T->surface;

    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int ly = y - b->y0, dy = 2 * ly + 1 - d;

        for (int x = b->cx0; x <= b->cx1; x++) {
            int lx = x - b->x0, dx = 2 * lx + 1 - d;

            if (dx * dx + dy * dy > d * d)
                continue;
            row[x] = c;
            if (tri && lx >= tx && lx < tx + tw && ly >= ty && ly < ty + th) {
                int u = lx - tx, v = 2 * (ly - ty) + 1 - th;

                if ((v < 0 ? -v : v) * tw < th * (tw - u))
                    row[x] = 0xFFFF;
            }
        }
    }
}

OVL_TEXT(kids) static void disc_at(int x, int y, int d, int tri, int col)
{
    display_custom(x, y, x + d - 1, y + d - 1, disc_band, (uint32_t)d | (uint32_t)tri << 7 | (uint32_t)col << 8, 0);
}

/* The position dots: arg = the selected one. 6 x 6 dots, the selected one a 16 x 6 pill, 6 px apart,
 * the row centred; each item takes 12 px (the pill 10 more). */
OVL_TEXT(kids) static void dots_band(const display_band_t *b)
{
    int sel = (int)b->arg, pill = sel * 12;

    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int inset = k_inset3[y - DOT_Y];

        for (int x = b->cx0; x <= b->cx1; x++) {
            int rel = x - b->x0, o, w, r;

            if (rel >= pill && rel < pill + 16) {
                o = rel - pill;
                w = 16;
                r = 1;
            } else {
                int k = rel < pill ? rel : rel - 10;

                o = k % 12;
                w = 6;
                r = 0;
                if (o >= 6)
                    continue;
            }
            if (o >= inset && o < w - inset)
                row[x] = r ? T->accent : T->divider;
        }
    }
}

OVL_TEXT(kids) static void no_cards(void)
{
    uint16_t c = T->divider;

    dashed(CARD_X, CARD_Y, CARD_S, 1, c);
    dashed(CARD_X, CARD_Y + CARD_S - LINE, CARD_S, 1, c);
    dashed(CARD_X, CARD_Y, CARD_S, 0, c);
    dashed(CARD_X + CARD_S - LINE, CARD_Y, CARD_S, 0, c);
    ui_fill(CARD_X + CARD_S / 2 - 3, CARD_Y + CARD_S / 2 - 20, 6, 40, c);     /* the plus */
    ui_fill(CARD_X + CARD_S / 2 - 20, CARD_Y + CARD_S / 2 - 3, 40, 6, c);
}

/* Is card idx the one the player has (playing or paused)? Its queue's folder is the card's. */
OVL_TEXT(kids) static int is_playing(int idx)
{
    char path[160];
    int st = player_get_state();

    if (st != PLAYER_PLAYING && st != PLAYER_PAUSED)
        return 0;
    snprintf(path, sizeof path, CARDS_DIR "/%s", dirlist_name(idx));
    return !strcmp(path, player_source());
}

/* The player as the screens show it: 0 stopped (or ended), 1 playing, 2 paused. */
OVL_TEXT(kids) static int pstate(void)
{
    int st = player_get_state();

    return st == PLAYER_PLAYING ? 1 : st == PLAYER_PAUSED ? 2 : 0;
}

/* How much of the track is played, in progress-bar px. */
OVL_TEXT(kids) static int prog_px(void)
{
    audio_status_t a;

    audio_status(&a);
    if (!a.seq || !a.track.frames)
        return 0;
    return a.frames >= a.track.frames ? PROG_W : (int)((uint64_t)a.frames * PROG_W / a.track.frames);
}

static uint32_t tag_at(void *u, uint32_t off, void *buf, uint32_t n)
{
    long got;

    if (fs_seek((fs_file_t *)u, (long)off) < 0)
        return 0;
    got = fs_read((fs_file_t *)u, buf, n);
    return got > 0 ? (uint32_t)got : 0u;
}

/* The queue's current track when the player has let go of it (the card ended): its title tag, else its
 * file name as Now Playing shows it. Read from the file: the player's own tags are gone with the track. */
OVL_TEXT(kids) static void last_title(char *out, int cap)
{
    const fs_ref_t *r = queue_ref(queue_pos());
    char name[FS_NAME_MAX];
    tag_info_t ti;
    fs_file_t *f;
    int kind;

    out[0] = 0;
    if (!r || fs_ref_name(r, name, sizeof name) != 0)
        return;
    split_name(name, 1, out, (unsigned long)cap);
    kind = dirlist_kind(name);
    if (!g_cfg.tags || kind == DL_WMA || kind == DL_DSF || kind == DL_DFF || !(f = fs_open_ref(r)))
        return;
    memset(&ti, 0, sizeof ti);
    if (tags_read(tag_at, f, (uint32_t)fs_file_size(f),
                  kind == DL_FLAC ? TAGS_FLAC : kind == DL_WAV ? TAGS_WAV : kind == DL_M4A ? TAGS_MP4 :
                  kind == DL_OGG || kind == DL_OPUS ? TAGS_OGG : TAGS_MP3, &ti) == 0 && ti.title[0])
        snprintf(out, (unsigned long)cap, "%s", ti.title);
    fs_close(f);
}

/* The track's title (its tag, else its file name as Now Playing shows it), up to two lines of T17, then
 * "x / y". The second line is cut with "..." when the title is longer. When the card has ended the player
 * has no track: the queue's last one (last_title). */
OVL_TEXT(kids) static void track_text(int cur, int n, int done)
{
    track_info_t ti;
    char t[sizeof ti.title], b[sizeof ti.title], xy[16];
    text_line_t ln[2];
    const font_t *f;
    int k;

    player_get_track(&ti);
    t[0] = 0;
    if (!done)
        split_name(ti.title, !ti.artist[0], t, sizeof t);
    else
        last_title(t, sizeof t);
    f = look_font(t, &font_t17);
    k = text_wrap(f, t, -1, COL_W, 2, ln);
    for (int i = 0; i < k; i++) {
        memcpy(b, t + ln[i].off, ln[i].len);
        b[ln[i].len] = 0;
        label(f, COL_X, 32 + 20 * i, COL_W, 0, b, T->text);
    }
    snprintf(xy, sizeof xy, "%d / %d", cur + 1, n);
    label(&font_b13, COL_X, 82, COL_W, 0, xy, T->text_dim);
}

/* "m:ss" (h:mm:ss from an hour: as Now Playing's; screens.c's and lib_ui.c's are static). */
OVL_TEXT(kids) static void clock_str(char *o, int cap, uint32_t s)
{
    if (s >= 3600u)
        snprintf(o, (unsigned)cap, "%u:%02u:%02u", (unsigned)(s / 3600u), (unsigned)(s / 60u % 60u), (unsigned)(s % 60u));
    else
        snprintf(o, (unsigned)cap, "%u:%02u", (unsigned)(s / 60u), (unsigned)(s % 60u));
}

/* The times under the bar: elapsed left, what is left right ("-" in Retro: PX has no minus sign). */
OVL_TEXT(kids) static void times(int done)
{
    track_info_t ti;
    char a[12], r[16];
    uint32_t dur, pos;
    int px = g_cfg.look;

    player_get_track(&ti);
    if (!done)
        s_dur = (uint16_t)(ti.duration_ms > 0 ? ti.duration_ms / 1000 : 0);
    dur = s_dur;
    pos = done ? dur : (uint32_t)(player_get_position_ms() / 1000);
    memcpy(r, px ? "-" : "\xE2\x88\x92", px ? 2 : 4);
    clock_str(a, sizeof a, pos);
    clock_str(r + strlen(r), (int)sizeof r - (int)strlen(r), dur > pos ? dur - pos : 0);
    label(&font_b13, PROG_X, TIME_Y, 100, 0, a, T->text_dim);
    label(&font_b13, PROG_X + PROG_W - 100, TIME_Y, 100, 2, r, T->text_dim);
}

OVL_TEXT(kids) static void card_screen(void)
{
    int st = pstate();                   /* (first: it marks the heard track in the queue) */
    int n = queue_count() - queue_first(), cur = queue_pos() - queue_first();
    int done = !st;                      /* the card ended: like paused, every track behind us */

    s_prog = (uint16_t)prog_px();
    s_sec = (uint16_t)(player_get_position_ms() / 1000);

    card_at(s_sel, SCREEN_X, SCREEN_Y, 0, st != 1);
    if (st != 1)
        disc_at(SCREEN_X + (CARD_S - 48) / 2, SCREEN_Y + (CARD_S - 48) / 2, 48, 1, 0);
    label(&font_m13, COL_X, 12, NAME_W, 0, dirlist_name(s_sel), T->text_dim);
    if (n > 0) {
        if (cur < 0 || cur >= n)
            cur = n - 1;
        track_text(cur, n, done);
        if (n <= MAX_DOTS) {
            int x = COL_X;

            for (int i = 0; i < n; i++) {
                if (i == cur && !done) {
                    disc_at(x, TDOT_Y - 2, 12, 0, 0);
                    x += 12 + 6;
                } else {
                    disc_at(x, TDOT_Y, 8, 0, done || i < cur ? 1 : 2);
                    x += 8 + 6;
                }
            }
        } else {                         /* too many for dots: a bar, filled to a marker */
            int mx = COL_X + (done ? COL_W : cur * COL_W / (n - 1));

            ui_fill(COL_X, 110, COL_W, 6, T->divider);
            ui_fill(COL_X, 110, mx - COL_X, 6, T->text_dim);
            disc_at(mx - 6, 107, 12, 0, 0);
        }
    }
    pill(PROG_X, PROG_Y, PROG_W, T->bar_track);
    if (done || s_prog >= 2)
        pill(PROG_X, PROG_Y, done ? PROG_W : s_prog, T->bar_fill);
    times(done);
}

/* The volume band: the speaker (the BT icon when that is the output) and ten steps, lit for the share of
 * the way from Now Playing's bar bottom to the cap (all ten: at the cap). */
OVL_TEXT(kids) static void vol_band(void)
{
    int range = g_cfg.kids_vol_max - VOL_LOW, v = player_get_volume() - VOL_LOW, lit;

    lit = range > 0 ? (v * 10 + range / 2) / range : v >= range ? 10 : 0;
    lit = lit < 0 ? 0 : lit > 10 ? 10 : lit;
    ui_fill(0, VOL_Y, DISPLAY_W, DISPLAY_H - VOL_Y, T->keybar_bg);
    ui_icon(bt_routed() ? ICON_BT : ICON_SPEAKER, 60, VOL_Y + 15, T->text);
    for (int i = 0; i < 10; i++) {
        int x = 86 + 18 * i, y = VOL_Y + 15;
        uint16_t c = i < lit ? T->bar_fill : T->bar_track;

        ui_fill(x + 2, y, 10, 12, c);     /* radius 2 */
        ui_fill(x + 1, y + 1, 12, 10, c);
        ui_fill(x, y + 2, 14, 8, c);
    }
}

/* ---- the screensaver and the clock ------------------------------------------------------------- */

#define SV_COVER_X 36                    /* the saver's cover (56 px) and its text column */
#define SV_COVER_Y 36
#define SV_COL_X 120
#define SV_COL_W 180
#define SV_BAR_Y 104
#define SV_MIN_PAUSED 1u                 /* minutes a paused (or stopped) player's screen stays up */
#define SV_NEVER 0x7FFFFFFFu             /* ms: no screen-off */

/* "7:45" (or "07:45" on the 24 h clock) of the wall clock; 0 while the time is not known. */
OVL_TEXT(kids) static int hm_str(char *o, int cap)
{
    uint32_t s;
    unsigned h;

    if (wallclock_now(&s))
        return 0;
    h = (unsigned)(s / 3600u % 24u);
    if (g_cfg.clock != CFG_CLOCK_24)
        h = (h + 11u) % 12u + 1u;
    snprintf(o, (unsigned)cap, g_cfg.clock == CFG_CLOCK_24 ? "%02u:%02u" : "%u:%02u", h, (unsigned)(s / 60u % 60u));
    return 1;
}

/* What the saver shows: 1 what plays, 2 the paused one, 3 the clock (nothing plays, the time is known),
 * 0 nothing: the screen goes off at the screen-off time as it always did. */
OVL_TEXT(kids) static int saver_mode(void)
{
    char t[8];
    int st = pstate();

    return st ? st : hm_str(t, sizeof t) ? 3 : 0;
}

/* The big clock: seven-segment digits 44 x 78, stroke 9, centred; the unlit segments faint. */
OVL_TEXT(kids) static void big_clock(void)
{
    char t[8];

    if (!hm_str(t, sizeof t))
        return;
    seg_draw((DISPLAY_W - ((int)strlen(t) - 1) * 53 - 9) / 2, (DISPLAY_H + 78) / 2, 44, 78, 9, t, T->text, T->surface);
}

/* What plays, small: the cover left, the card's name, the title (two lines), a thin progress line (to
 * where it is now), the time bottom left. Paused: the cover dimmed with the play badge on it. */
OVL_TEXT(kids) static void saver_playing(int paused)
{
    track_info_t ti;
    char t[sizeof ti.title], b[sizeof ti.title];
    text_line_t ln[2];
    const font_t *f;
    int idx = -1, k;

    cards_need();
    for (int i = 0; s_ok && i < s_n; i++)
        if (is_playing(i))
            idx = i;
    if (idx >= 0) {
        display_custom(SV_COVER_X, SV_COVER_Y, SV_COVER_X + 55, SV_COVER_Y + 55, card_band,
                       (uint32_t)idx | (uint32_t)paused << 6 | (uint32_t)(SV_COVER_X + 64) << 7 | 1u << 16, 1);
        label(&font_m13, SV_COL_X, 30, SV_COL_W, 0, dirlist_name(idx), T->text_dim);
    }
    if (paused)
        disc_at(SV_COVER_X + 16, SV_COVER_Y + 16, 24, 1, 0);
    player_get_track(&ti);
    split_name(ti.title, !ti.artist[0], t, sizeof t);
    f = look_font(t, &font_t17);
    k = text_wrap(f, t, -1, SV_COL_W, 2, ln);
    for (int i = 0; i < k; i++) {
        memcpy(b, t + ln[i].off, ln[i].len);
        b[ln[i].len] = 0;
        label(f, SV_COL_X, 50 + 20 * i, SV_COL_W, 0, b, T->text);
    }
    ui_fill(SV_COL_X, SV_BAR_Y, SV_COL_W, 2, T->divider);
    ui_fill(SV_COL_X, SV_BAR_Y, prog_px() * SV_COL_W / PROG_W, 2, T->text_dim);
    if (hm_str(b, sizeof b))
        label(&font_b13, 24, 138, 100, 0, b, T->text_dim);
}

OVL_TEXT(kids) static void saver_draw(void)
{
    int mode = saver_mode();

    s_bat = bat_state();
    bat_draw();
    if (mode == 3)
        big_clock();
    else if (mode)
        saver_playing(mode == 2);
}

/* The key that wakes the saver: back to the screen the child had, at the user's brightness. */
OVL_TEXT(kids) static void saver_end(void)
{
    power_saver(0, 0);
    log_printf("kids: saver off");
    ui_invalidate_all();
}

/* Every tick: does the screen show the saver, and how long may it stay up (power_saver). Redraws only
 * when what it shows changes. */
OVL_TEXT(kids) static void saver_tick(void)
{
    uint32_t off_s = config_screen_off_s(), extra = 0, sig, s;
    int mode = yields() || !off_s ? 0 : saver_mode();
    int want = mode && power_key_idle_ms() >= off_s * 1000u;

    if (s_sv == 2 && power_key_idle_ms() > 2000u)
        s_sv = 0;                        /* (a waking key's release that never came) */
    if (mode)
        extra = mode == 2 ? SV_MIN_PAUSED * 60000u : g_cfg.kids_saver_off ? g_cfg.kids_saver_off * 60000u : SV_NEVER;
    sig = (uint32_t)mode | (uint32_t)(queue_pos() & 0x1FF) << 2 | (uint32_t)bat_state() << 11;
    if (!wallclock_now(&s))
        sig |= s / 60u << 16;
    if (s_gen != g_dl_gen)
        sig = ~sig;                      /* (the cover's listing is not ours: draw again) */
    if (want != (s_sv & 1)) {
        s_sv = (uint8_t)want;
        log_printf("kids: saver %s, mode %d, off %u s later", want ? "on" : "off", mode, (unsigned)(extra / 1000u));
        ui_invalidate_all();
    } else if (want && sig != s_ssig) {
        ui_invalidate_all();
    }
    s_ssig = sig;
    power_saver(want, extra);
}

/* ---- power off --------------------------------------------------------------------------------- */

/* Is pixel (x, y) in a w x h rectangle with corners of radius r? */
OVL_TEXT(kids) static int in_rr(int x, int y, int w, int h, int r)
{
    int ex, ey;

    if (x < 0 || y < 0 || x >= w || y >= h)
        return 0;
    ex = x < r ? 2 * (r - x) - 1 : x >= w - r ? 2 * (x - (w - r)) + 1 : 0;
    ey = y < r ? 2 * (r - y) - 1 : y >= h - r ? 2 * (y - (h - r)) + 1 : 0;
    return ex * ex + ey * ey <= 4 * r * r;
}

/* The battery's outline: 108 x 56, 6 px thick, radius 10; arg 0 danger (empty), 1 success (charging). */
OVL_TEXT(kids) static void batt_band(const display_band_t *b)
{
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int ly = y - b->y0;

        for (int x = b->cx0; x <= b->cx1; x++) {
            int lx = x - b->x0;

            if (in_rr(lx, ly, 108, 56, 10) && !in_rr(lx - 6, ly - 6, 96, 44, 4))
                row[x] = b->arg ? T->success : T->danger;
        }
    }
}

#define MOON_BG 0x194B                   /* #1F2A5A */
#define MOON_FG 0xF735                   /* #F5E6A8 */

/* The moon card (112 px, radius 8): a crescent of two circles and two stars. */
OVL_TEXT(kids) static void moon_band(const display_band_t *b)
{
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int ly = y - b->y0;

        for (int x = b->cx0; x <= b->cx1; x++) {
            int lx = x - b->x0, ax = lx - 50, ay = ly - 58, bx = lx - 64, by = ly - 48;

            if (!in_rr(lx, ly, CARD_S, CARD_S, 8))
                continue;
            row[x] = (ax * ax + ay * ay <= 30 * 30 && bx * bx + by * by > 26 * 26) ||
                     (lx >= 84 && lx < 87 && ly >= 26 && ly < 29) || (lx >= 20 && lx < 23 && ly >= 22 && ly < 25) ?
                     MOON_FG : MOON_BG;
        }
    }
}

/* A "Z" of s px, stroke t: two bars and the diagonal between them. */
OVL_TEXT(kids) static void zed(int x, int y, int s, int t, uint16_t c)
{
    ui_fill(x, y, s, t, c);
    ui_fill(x, y + s - t, s, t, c);
    for (int i = 0; i < s - 2 * t; i++)
        ui_fill(x + (s - t) * (s - 2 * t - 1 - i) / (s - 2 * t - 1), y + t + i, t, 1, c);
}

/* The power-off pictures, drawn and flushed here (the main loop is not running): the empty battery, its
 * one segment blinking for 1.5 s, or the moon with its Z z z for about half a second more than the 0.5 s
 * power_off waits. 1 when drawn. */
OVL_TEXT(kids) int kids_off(int battery)
{
    power_saver(0, 0);
    if (battery) {
        for (int i = 0; i < 6; i++) {    /* 250 ms on, 250 ms off, ... */
            display_clear(T->background);
            display_custom(100, 55, 207, 110, batt_band, 0, 0);
            ui_fill(212, 73, 10, 20, T->danger);
            if (!(i & 1))
                ui_fill(114, 69, 22, 28, T->danger);
            display_flush_rows(0, DISPLAY_H - 1);
            delay_ms(250);
        }
        return 1;
    }
    display_clear(T->background);
    display_custom(104, 22, 104 + CARD_S - 1, 22 + CARD_S - 1, moon_band, 0, 0);
    zed(226, 52, 22, 4, T->text);
    zed(252, 36, 17, 3, T->text_dim);
    zed(276, 22, 13, 2, T->text_dim);
    display_flush_rows(0, DISPLAY_H - 1);
    delay_ms(500);
    return 1;
}

/* ---- moments: headphones out, charging, a card without songs ------------------------------------ */

/* Does the segment s (x1, y1, x2, y2 in quarter pixels) pass within sqrt(r2) of (px, py)? No division. */
OVL_TEXT(kids) static int seg_near(int px, int py, const uint8_t *s, int r2)
{
    int dx = s[2] - s[0], dy = s[3] - s[1], ex = px - s[0], ey = py - s[1];
    int l = dx * dx + dy * dy, t = ex * dx + ey * dy;
    int64_t cross;

    if (t <= 0)
        return ex * ex + ey * ey <= r2;
    if (t >= l) {
        ex = px - s[2];
        ey = py - s[3];
        return ex * ex + ey * ey <= r2;
    }
    cross = ex * dy - ey * dx;
    return cross * cross <= (int64_t)r2 * l;
}

/* The whole screen 65 % black (what is already drawn, mixed toward black). */
OVL_TEXT(kids) static void dim_band(const display_band_t *b)
{
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;

        for (int x = b->cx0; x <= b->cx1; x++)
            row[x] = blend(row[x], 0, 11);
    }
}

/* Headphones, white, 48 x 48: a headband arc (5 px) and two rounded ear cups. */
OVL_TEXT(kids) static void phones_band(const display_band_t *b)
{
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int ly = y - b->y0, dy = 2 * ly - 45;

        for (int x = b->cx0; x <= b->cx1; x++) {
            int lx = x - b->x0, dx = 2 * lx - 47, d2 = dx * dx + dy * dy;

            if ((ly <= 24 && d2 <= 42 * 42 && d2 >= 32 * 32) || in_rr(lx - 2, ly - 24, 12, 20, 5) ||
                in_rr(lx - 34, ly - 24, 12, 20, 5))
                row[x] = 0xFFFF;
        }
    }
}

/* An empty box, 28 x 28: an isometric cube with its lid open, 2.5 px strokes in text_dim. Segments in
 * quarter pixels: the opening's rhombus, three edges down, the bottom's two. */
static const uint8_t k_box[9][4] OVL_RODATA(kids) = {
    { 56, 12, 100, 34 }, { 100, 34, 56, 56 }, { 56, 56, 12, 34 }, { 12, 34, 56, 12 },
    { 12, 34, 12, 78 }, { 100, 34, 100, 78 }, { 56, 56, 56, 100 }, { 12, 78, 56, 100 }, { 56, 100, 100, 78 } };

OVL_TEXT(kids) static void box_band(const display_band_t *b)
{
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;

        for (int x = b->cx0; x <= b->cx1; x++)
            for (int i = 0; i < 9; i++)
                if (seg_near(4 * (x - b->x0) + 2, 4 * (y - b->y0) + 2, k_box[i], 25)) {
                    row[x] = T->text_dim;
                    break;
                }
    }
}

/* The charging bolt, 22 x 52 at (134, 52) in white with a 3 px outline in the background: the box's
 * corners in quarter pixels, from (134, 52); the band begins 3 px before that for the outline. */
static const uint8_t k_bolt_pt[7][2] OVL_RODATA(kids) = { { 44, 0 }, { 88, 0 }, { 60, 76 }, { 88, 76 }, { 20, 208 }, { 32, 116 }, { 0, 116 } };

OVL_TEXT(kids) static void bolt_band(const display_band_t *b)
{
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;

        for (int x = b->cx0; x <= b->cx1; x++) {
            int px = 4 * (x - 134) + 2, py = 4 * (y - 52) + 2, in = 0, near = 0;

            for (int i = 0; i < 7; i++) {
                const uint8_t *p = k_bolt_pt[i], *q = k_bolt_pt[(i + 1) % 7];
                uint8_t s[4] = { p[0], p[1], q[0], q[1] };
                int dy = q[1] - p[1], dx = q[0] - p[0];

                if ((p[1] > py) != (q[1] > py) && (dy > 0 ? dx * (py - p[1]) > (px - p[0]) * dy :
                                                             dx * (py - p[1]) < (px - p[0]) * dy))
                    in ^= 1;
                near |= seg_near(px, py, s, 144);
            }
            if (in)
                row[x] = 0xFFFF;
            else if (near)
                row[x] = T->background;
        }
    }
}

/* The charging screen: the battery outline and tip, three segments lit one by one up to the level (a
 * step every 500 ms), the bolt over it. */
OVL_TEXT(kids) static void charge_draw(void)
{
    int lit = 1 + (int)s_ovs, segs = (s_bat & 3) + 1;

    display_custom(100, 55, 207, 110, batt_band, 1, 0);
    ui_fill(212, 73, 10, 20, T->success);
    for (int i = 0; i < 3; i++)
        ui_fill(114 + 28 * i, 69, 22, 28, i < lit && i < segs ? T->success : T->surface);
    display_custom(131, 49, 158, 106, bolt_band, 0, 0);
}

/* Over the screen: it dimmed, a big headphones badge. */
OVL_TEXT(kids) static void phones_draw(void)
{
    display_custom(0, 0, DISPLAY_W - 1, DISPLAY_H - 1, dim_band, 0, 0);
    disc_at(120, 45, 80, 0, 0);
    display_custom(136, 61, 183, 108, phones_band, 0, 0);
}

OVL_TEXT(kids) static int audio_cb(void *u, const char *name, const fs_ref_t *r)
{
    if (!(r->flags & FS_REF_DIR) && name[0] != '.' && dirlist_kind(name))
        s_found = 1;
    return s_found;
}

/* Does card idx have no song? Looked at once per card (the folder's own entries, as the card's start
 * takes them), remembered until the listing is read again. */
OVL_TEXT(kids) static int card_empty(int idx)
{
    if (!(s_known >> idx & 1u)) {
        char path[160];

        snprintf(path, sizeof path, CARDS_DIR "/%s", dirlist_name(idx));
        s_found = 0;
        fs_scan(path, audio_cb, NULL);
        s_known |= 1u << idx;
        if (!s_found)
            s_empty |= 1u << idx;
    }
    return (int)(s_empty >> idx & 1u);
}

/* A moment begins: the screen shows it for its time (kids_tick takes it off). */
OVL_TEXT(kids) static void ov_start(int kind)
{
    s_ovk = (uint8_t)kind;
    s_ovs = 0;
    s_at = time_stamp(time_ms());
    ui_invalidate_all();
}

/* Every tick: the moments' triggers and clock. Headphones out: the player went from playing to paused
 * with the jack empty, the plug seen within 2 s (ap_ui.c's debounce lags the jack; our own pause, with a
 * plug in, does not count). The cable in: charging, for 5 s. The shake: five steps of 60 ms. */
OVL_TEXT(kids) static void ov_tick(void)
{
    int st = pstate(), j = board_jack(), vb = power_battery()->vbus != 0;
    uint32_t t, per, step;

    if (j)
        s_jk_at = time_stamp(time_ms());
    if (s_pst == 1 && st == 2 && !j && s_jk_at && time_ms() - s_jk_at < 2000u)
        ov_start(OV_HEADPHONES);
    if (vb && !s_vb)
        ov_start(OV_CHARGING);
    s_pst = (uint8_t)st;
    s_vb = (uint8_t)vb;
    if (!s_ovk)
        return;
    t = time_ms() - s_at;
    if (t >= (s_ovk == OV_HEADPHONES ? 3000u : s_ovk == OV_CHARGING ? 5000u : 300u)) {
        s_ovk = 0;
        ui_invalidate_all();
        return;
    }
    per = s_ovk == OV_CHARGING ? 500u : s_ovk == OV_SHAKE ? 60u : 3000u;
    step = t / per;
    if (s_ovk == OV_CHARGING && step > 2)
        step = 2;
    if (step != s_ovs) {
        s_ovs = (uint8_t)step;
        if (s_ovk == OV_CHARGING)
            ui_invalidate(100, 49, 222, 115);
        else
            ui_invalidate_all();
    }
}

/* How long the parent has held what leaves kids mode in the layer: MENU (exit), or PLAY (the USB
 * question) when a cable is in. */
OVL_TEXT(kids) static uint32_t exit_held(void)
{
    uint32_t m = input_held_ms(KEY_MENU), p = ap_cable() ? input_held_ms(KEY_SELECT) : 0;

    return m > p ? m : p;
}

/* 1 when drawn; 0 when a page of the normal UI is on top (it draws itself). */
OVL_TEXT(kids) int kids_draw(void)
{
    if (yields())
        return 0;
    ui_fill(0, 0, DISPLAY_W, DISPLAY_H, T->background);
    if (s_sv & 1) {
        saver_draw();
        return 1;
    }
    s_bat = bat_state();
    bat_draw();
    cards_need();
    if (!s_ok)
        return 1;                        /* (the computer has the disk) */
    if (s_card && !queue_count())
        s_card = 0;
    if (s_ovk == OV_CHARGING) {
        charge_draw();
    } else if (s_card) {
        card_screen();
    } else if (!s_n) {
        no_cards();
    } else {
        int n = s_n, w = 12 * (n - 1) + 16;

        if (n > 1) {                     /* (two cards: the other one on both sides) */
            int l = (s_sel + n - 1) % n, r = (s_sel + 1) % n;

            card_at(l, -40, CAR_Y, 1, 0);
            card_at(r, DISPLAY_W - 72, CAR_Y, 1, 0);
            if (is_playing(l))
                disc_at(-40 + 84, CAR_Y + 6, 24, 1, 0);
            if (is_playing(r))
                disc_at(DISPLAY_W - 72 + 6, CAR_Y + 6, 24, 1, 0);      /* (only 72 px of it show: the badge at its left) */
        }
        static const int8_t shake[5] = { 6, -6, 4, -4, 0 };
        int e = card_empty(s_sel), x = CARD_X + (s_ovk == OV_SHAKE ? shake[s_ovs < 5 ? s_ovs : 4] : 0);

        card_at(s_sel, x, CAR_Y, 0, e);
        if (e) {                         /* no songs: the cover dimmed, an empty box on a disc */
            disc_at(x + 32, CAR_Y + 32, 48, 0, 3);
            display_custom(x + 42, CAR_Y + 42, x + 69, CAR_Y + 69, box_band, 0, 0);
        } else if (is_playing(s_sel)) {
            disc_at(x + 84, CAR_Y + 6, 24, 1, 0);
        }
        label(&font_m13, 40, NAME_Y, DISPLAY_W - 80, 1, dirlist_name(s_sel), T->text);
        display_custom((DISPLAY_W - w) / 2, DOT_Y, (DISPLAY_W - w) / 2 + w - 1, DOT_Y + DOT_H - 1, dots_band,
                       (uint32_t)s_sel, 0);
    }
    if (s_ovk == OV_HEADPHONES)
        phones_draw();
    if (s_vol_at && time_ms() - s_vol_at < VOL_MS)
        vol_band();
    if (s_layer_at) {                    /* the parent's bar over the top, MENU's or PLAY's hold filling it */
        uint32_t held = exit_held();

        ui_fill(0, 0, DISPLAY_W, BAR_H, T->keybar_bg);
        ui_fill(0, BAR_H - 2, (int)((held < PARENT_EXIT_MS ? held : PARENT_EXIT_MS) * DISPLAY_W / PARENT_EXIT_MS), 2,
                T->accent);
    }
    return 1;
}

/* Start the selected card from its first track: queue its folder (as the Folders browser does) and
 * play. 0, or < 0 with the carousel staying. The listing is KAARTEN's (cards_need). */
OVL_TEXT(kids) static int card_start(void)
{
    char dir[120], path[160];
    int n, i, rc;

    snprintf(dir, sizeof dir, CARDS_DIR "/%s", dirlist_name(s_sel));
    n = dirlist_load(dir, NULL, 0, NULL);
    for (i = 0; i < n && dirlist_is_dir(i); i++)
        ;
    if (i >= n)
        return PLAYER_ERR_EMPTY;         /* (no tracks: stay on the carousel) */
    snprintf(path, sizeof path, "%s/%s", dir, dirlist_name(i));
    rc = player_open(path);
    if (rc == PLAYER_OK) {
        if (audio_paused())              /* else player_play() resumes the old track, not this one */
            player_stop();
        rc = player_play();
    }
    log_printf("kids: card %d: %d", s_sel, rc);
    return rc;
}

/* Play the track at play-order pos (-1: nothing). A paused player plays on, as Now Playing's skips. */
OVL_TEXT(kids) static void go_to(int pos)
{
    if (pos < 0)
        return;
    if (audio_play(pos) == 0 && player_get_state() == PLAYER_PAUSED)
        player_play();
    ui_invalidate_all();
}

/* Carousel: BACK / MENU the previous / next card (round the ring), PLAY starts the card.
 * Card screen: BACK / MENU the previous / next track, PLAY pause / resume (or again, when it ended),
 * BACK held back to the carousel (the music goes on). 1 when handled; 0 when a page of the normal UI is
 * on top (it takes the key). */
OVL_TEXT(kids) int kids_key(const input_event_t *ev)
{
    int st;

    if (yields())
        return 0;
    if (s_sv && ev->gesture != IG_END) {  /* the saver: its waking key does nothing else (not even its release) */
        if (s_sv & 1)
            saver_end();
        s_sv = ev->gesture == IG_TAP || ev->gesture == IG_RELEASE ? 0 : 2;
        return 1;
    }
    if (s_ovk && s_ovk != OV_SHAKE) {    /* any key ends the headphones' or the charging screen */
        s_ovk = 0;
        ui_invalidate_all();
    }
    if (ev->gesture == IG_CHORD) {       /* VOL+ then VOL-: the first press's step undone (nav_key's, as the
                                          * pages': the volume it had, whatever the cap did to it) */
        if (s_vol_at && ev->t_ms - s_vol_t < 600u)
            player_set_volume(s_vol_was);
        s_vol_at = 0;
        ui_invalidate(0, VOL_Y, DISPLAY_W - 1, DISPLAY_H - 1);
        return 1;
    }
    if ((ev->key == KEY_UP || ev->key == KEY_DOWN) && (ev->gesture == IG_DOWN || ev->gesture == IG_REPEAT)) {
        int n = ev->gesture == IG_REPEAT ? ev->steps : 1, v = player_get_volume();

        if (ev->gesture == IG_DOWN) {
            s_vol_t = ev->t_ms;
            s_vol_was = (int16_t)v;
        }
        v += ev->key == nav_kmap(KEY_VOL_UP) ? n : -n;
        player_set_volume(v < -90 ? -90 : v > 0 ? 0 : v);      /* (the cap: player_volume_cap) */
        s_vol_at = time_stamp(time_ms());
        ui_invalidate(0, VOL_Y, DISPLAY_W - 1, DISPLAY_H - 1);
        return 1;
    }
    if (s_card && ev->key == KEY_BACK && ev->gesture == IG_HOLD) {
        s_card = 0;
        ui_invalidate_all();
        return 1;
    }
    if (ev->gesture != IG_TAP)
        return 1;
    cards_need();
    if (ev->key == KEY_SELECT) {
        if (!s_n || !s_ok)
            return 1;
        if (!s_card && card_empty(s_sel)) {      /* no songs: the card shakes its head */
            ov_start(OV_SHAKE);
            return 1;
        }
        st = pstate();
        if (s_card && st) {
            if (st == 1)
                player_pause();
            else
                player_play();
        } else if (!s_card && st && is_playing(s_sel)) {
            s_card = 1;                  /* (already ours: no restart) */
        } else if (card_start() == 0) {
            s_card = 1;
        }
        ui_invalidate_all();
    } else if (ev->key != KEY_BACK && ev->key != KEY_MENU) {
        return 1;
    } else if (s_card) {
        int p = queue_pos();

        if (ev->key == KEY_BACK)         /* (BACK = next, as in the carousel) */
            go_to(p + 1 < queue_count() ? queue_next_pos() : -1);
        else
            go_to(p > queue_first() ? queue_prev_pos() : -1);
    } else if (s_n > 1) {
        /* BACK = next card, MENU = previous: the way the buttons sit on the player (tested by hand) */
        s_sel = (uint8_t)(ev->key == KEY_BACK ? (s_sel + 1) % s_n : (s_sel + s_n - 1) % s_n);
        ui_invalidate_all();
    }
    return 1;
}

/* The screen follows the player: a state or track change redraws it, the progress bar about once a
 * second (its own band), and a listing that is not ours any more (the play queue read a folder) is read
 * again by the redraw. */
OVL_TEXT(kids) static void follow(void)
{
    uint16_t sig;

    if (yields() || !power_screen_on() || !s_ok)
        return;
    if (s_gen != g_dl_gen) {
        ui_invalidate_all();
        return;
    }
    sig = (uint16_t)(pstate() | (s_card ? (queue_pos() & 0x1FF) << 2 : 0));
    if (sig != s_sig) {
        s_sig = sig;
        ui_invalidate_all();
    } else if (s_card) {
        int px = prog_px();
        uint16_t sec = (uint16_t)(player_get_position_ms() / 1000);

        if (px != s_prog || sec != s_sec) {
            s_prog = (uint16_t)px;
            s_sec = sec;
            ui_invalidate(0, BAND_Y, DISPLAY_W - 1, DISPLAY_H - 1);
        }
    }
}

/* The parent exit: the shortcut layer is up (VOL+ held, then VOL-) and MENU is held for 3 s (or PLAY, with
 * a cable in: the USB question). The layer would close after 2 s: it stays while the key is down. The bar's fill grows every 100 ms. */
OVL_TEXT(kids) void kids_tick(void)
{
    uint32_t held = exit_held();
    uint8_t step = (uint8_t)(!s_layer_at ? 0 : held < PARENT_EXIT_MS ? held / 100u : PARENT_EXIT_MS / 100u);

    saver_tick();
    ov_tick();
    if (s_sv & 1)
        return;                          /* (the saver redraws itself) */
    follow();
    if (bat_state() != s_bat && power_screen_on() && !yields()) {
        s_bat = bat_state();
        ui_invalidate(BAT_X - 1, BAT_Y - 1, BAT_X + 23, BAT_Y + 10);
    }
    if (s_vol_at && time_ms() - s_vol_at >= VOL_MS) {      /* the band goes: the screen under it again */
        s_vol_at = 0;
        ui_invalidate(0, VOL_Y, DISPLAY_W - 1, DISPLAY_H - 1);
    }
    if (step != s_bar) {                 /* (the layer closing takes the bar off: s_bar back to 0) */
        s_bar = step;
        ui_invalidate(0, 0, DISPLAY_W - 1, BAR_H - 1);
    }
    if (!s_layer_at || !held)
        return;
    s_layer_at = time_stamp(time_ms());
    if (held < PARENT_EXIT_MS)
        return;
    s_layer_at = 0;
    frame_layer(NULL);
    if (input_held_ms(KEY_MENU) < PARENT_EXIT_MS) {      /* PLAY held: the cable question, for the parent */
        log_printf("kids: cable question");
        nav_push(&pg_cable, 0);
        ui_invalidate_all();
        return;
    }
    power_saver(0, 0);
    g_kids = 0;                          /* (g_cfg.kids stays: kids mode again at the next power-on) */
    g_idle = 0;
    s_ok = 0;                            /* (the cards read again next time) */
    s_card = 0;
    log_printf("kids: parent exit");
    nav_home();
    ui_invalidate_all();                 /* (nav_home does not, when Home is the page already) */
}
