/*
 * kids.c -- the kids mode's screen (docs: KINDERMODUS.md): mostly pictures, a little text, a child browses
 * with the buttons. The card carousel: every folder of /Internal/KAARTEN is a card, its cover112.rgb the
 * picture and the folder's name under the selected one; BACK and MENU step to the previous and the next
 * card. No cards: a dashed card outline with a plus sign. PLAY starts the selected card and opens the
 * card screen (the cover left; right of it the card name, the track title, "x / y" and a dot per track;
 * the progress bar and both times under; BACK / MENU step the track, PLAY pauses, BACK held goes back).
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
#include "drivers/display.h"
#include "services/config.h"
#include "services/dirlist.h"
#include "services/fs.h"
#include "services/input.h"
#include "services/log.h"
#include "player.h"
#include "services/ovl.h"
#include "services/power.h"
#include "services/queue.h"
#include "theme/theme.h"
#include "ui/frame.h"
#include "ui/nav.h"
#include "ui/ui.h"

#define CARD_X 104
#define CARD_Y 20                        /* the empty card's */
#define CAR_Y 14                         /* the carousel's cards */
#define NAME_Y 131                       /* the card name under the selected one: its box's top */
#define CARD_S 112                       /* the card is square */
#define DASH_ON 8
#define DASH_PERIOD 14
#define LINE 2
#define PARENT_EXIT_MS 3000u
#define CARDS_DIR "/Internal/KAARTEN"
#define COVER_NAME "cover112.rgb"
#define MAX_CARDS 24
#define DIM_A 11                         /* a dimmed card: 11/32 (35 %) card, the rest background */
#define DOT_Y 156
#define DOT_H 6
#define SCREEN_X 12                      /* the card screen's cover */
#define SCREEN_Y 12
#define COL_X 136                        /* its text column */
#define COL_W 172
#define TDOT_Y 108                       /* its track dots (the current one 2 px higher), or the bar (110) */
#define PROG_X 12
#define PROG_Y 138
#define PROG_W 296
#define PROG_H 4
#define TIME_Y 147                       /* the times' boxes' top */
#define BAND_Y 136                       /* what a second changes: the bar and the times */
#define MAX_DOTS 12
#define BAR_H 20                         /* the parent exit's bar (the header's rows) */

static uint8_t s_n;                      /* cards */
static uint8_t s_sel;                    /* the card in the middle */
static uint8_t s_gen;                    /* g_dl_gen of our listing */
static uint8_t s_ok;                     /* the listing is of KAARTEN (0: scan it) */
static uint8_t s_bar;                    /* the exit bar's fill, in 100 ms steps */
static uint8_t s_card;                   /* the card screen is up (else the carousel) */
static uint16_t s_prog;                  /* the progress bar's fill, px */
static uint16_t s_sec;                   /* the elapsed seconds the screen shows */
static uint16_t s_dur;                   /* the length of the track last played, s (the player forgets it when the card ends) */
static uint16_t s_sig;                   /* what the screen shows of the player: state and track (kids_tick) */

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

/* Radius 8 (cards) and radius 3 (dots): columns a row loses at each end, by its distance from the
 * nearest edge. */
static const uint8_t k_inset8[8] OVL_RODATA(kids) = { 5, 3, 2, 1, 1, 0, 0, 0 };
static const uint8_t k_inset3[6] OVL_RODATA(kids) = { 2, 1, 0, 0, 1, 2 };
static const uint16_t k_hues[8] OVL_RODATA(kids) = { 0xFB0C, 0xFCE8, 0xFE87, 0x4E4C, 0x2636, 0x44DF, 0xA37F, 0xFB56 };

/* The "no cover" tile's pixel: the card's colour with a white disc (diameter 56) at 25 %. */
OVL_TEXT(kids) static uint16_t tile_px(int lx, int ly, uint16_t col)
{
    int dx = 2 * lx - (CARD_S - 1), dy = 2 * ly - (CARD_S - 1);

    return dx * dx + dy * dy <= 56 * 56 ? blend(0xFFFF, col, 8) : col;
}

#define ROWS_AT_ONCE 8                   /* a band's cover rows read in two goes (1.8 KB of stack) */

/* One card: arg = card index | dim << 5 | paused << 6 | (x + 64) << 7. Its cover112.rgb is streamed from the file as
 * each band is drawn (no picture in RAM; as ui/nav.c's album grid); a folder without a usable one gets
 * the tile. Corners in the background colour; dimmed: mixed toward it; paused: 45 % black over it.
 * The box's top is the card's (the carousel and the card screen differ). If the listing is not ours any
 * more (the play queue read a folder meanwhile) nothing is drawn: kids_tick redraws. */
OVL_TEXT(kids) static void card_band(const display_band_t *b)
{
    uint16_t rows[ROWS_AT_ONCE * CARD_S];
    int idx = (int)(b->arg & 31u), dim = (int)(b->arg >> 5 & 1u), paused = (int)(b->arg >> 6 & 1u);
    int x0 = (int)(b->arg >> 7) - 64;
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
    snprintf(path, sizeof path, CARDS_DIR "/%s/" COVER_NAME, name);
    f = fs_open_read(path);
    if (f && (fs_file_size(f) != CARD_S * CARD_S * 2 || fs_seek(f, (long)(b->ya - b->y0) * CARD_S * 2) < 0)) {
        fs_close(f);
        f = NULL;
    }
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int ly = y - b->y0, r = ly < 8 ? ly : ly >= CARD_S - 8 ? CARD_S - 1 - ly : 8;
        int inset = r < 8 ? k_inset8[r] : 0;
        const uint16_t *src = NULL;

        if (f && (y - b->ya) % ROWS_AT_ONCE == 0) {
            int n = b->yb - y + 1 < ROWS_AT_ONCE ? b->yb - y + 1 : ROWS_AT_ONCE;

            have = fs_read(f, rows, (unsigned long)n * CARD_S * 2u) == (long)n * CARD_S * 2;
        }
        if (f && have)
            src = rows + (y - b->ya) % ROWS_AT_ONCE * CARD_S;
        for (int x = b->cx0; x <= b->cx1; x++) {
            int lx = x - x0;
            uint16_t p;

            if (lx < inset || lx >= CARD_S - inset) {
                row[x] = bg;
                continue;
            }
            p = src ? src[lx] : tile_px(lx, ly, col);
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
 * 1 text_dim, 2 divider. Outside the disc nothing is written. */
OVL_TEXT(kids) static void disc_band(const display_band_t *b)
{
    int d = (int)(b->arg & 127u), tri = (int)(b->arg >> 7 & 1u), col = (int)(b->arg >> 8 & 3u);
    int big = d > 30, tw = big ? 16 : 9, th = big ? 20 : 11, tx = (d - tw) / 2, ty = (d - th) / 2;
    uint16_t c = col == 0 ? T->accent : col == 1 ? T->text_dim : T->divider;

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

/* The track's title (its tag, else its file name as Now Playing shows it), up to two lines of T17, then
 * "x / y". The second line is cut with "..." when the title is longer. When the card has ended the player
 * has no track: the queue's last one, by its file name. */
OVL_TEXT(kids) static void track_text(int cur, int n, int done)
{
    track_info_t ti;
    char t[sizeof ti.title], b[sizeof ti.title], xy[16], name[FS_NAME_MAX];
    text_line_t ln[2];
    const font_t *f;
    int k;

    player_get_track(&ti);
    t[0] = 0;
    if (!done)
        split_name(ti.title, !ti.artist[0], t, sizeof t);
    else if (queue_ref(queue_pos()) && fs_ref_name(queue_ref(queue_pos()), name, sizeof name) == 0)
        split_name(name, 1, t, sizeof t);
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
    label(&font_m13, COL_X, 12, COL_W, 0, dirlist_name(s_sel), T->text_dim);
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

/* 1 when drawn; 0 when a page of the normal UI is on top (it draws itself). */
OVL_TEXT(kids) int kids_draw(void)
{
    if (yields())
        return 0;
    ui_fill(0, 0, DISPLAY_W, DISPLAY_H, T->background);
    cards_need();
    if (!s_ok)
        return 1;                        /* (the computer has the disk) */
    if (s_card && !queue_count())
        s_card = 0;
    if (s_card) {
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
        card_at(s_sel, CARD_X, CAR_Y, 0, 0);
        if (is_playing(s_sel))
            disc_at(CARD_X + 84, CAR_Y + 6, 24, 1, 0);
        label(&font_m13, 40, NAME_Y, DISPLAY_W - 80, 1, dirlist_name(s_sel), T->text);
        display_custom((DISPLAY_W - w) / 2, DOT_Y, (DISPLAY_W - w) / 2 + w - 1, DOT_Y + DOT_H - 1, dots_band,
                       (uint32_t)s_sel, 0);
    }
    if (s_layer_at) {                    /* the parent exit: a bar over the top, MENU's hold filling it */
        uint32_t held = input_held_ms(KEY_MENU);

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

        if (ev->key == KEY_MENU)
            go_to(p + 1 < queue_count() ? queue_next_pos() : -1);
        else
            go_to(p > queue_first() ? queue_prev_pos() : -1);
    } else if (s_n > 1) {
        s_sel = (uint8_t)(ev->key == KEY_MENU ? (s_sel + 1) % s_n : (s_sel + s_n - 1) % s_n);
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

/* The parent exit: the shortcut layer is up (VOL+ held, then VOL-) and MENU is held for 3 s. The layer
 * would close after 2 s: it stays while MENU is down. The bar's fill grows every 100 ms. */
OVL_TEXT(kids) void kids_tick(void)
{
    uint32_t held = input_held_ms(KEY_MENU);
    uint8_t step = (uint8_t)(!s_layer_at ? 0 : held < PARENT_EXIT_MS ? held / 100u : PARENT_EXIT_MS / 100u);

    follow();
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
    g_kids = 0;                          /* (g_cfg.kids stays: kids mode again at the next power-on) */
    g_idle = 0;
    s_ok = 0;                            /* (the cards read again next time) */
    s_card = 0;
    log_printf("kids: parent exit");
    nav_home();
    ui_invalidate_all();                 /* (nav_home does not, when Home is the page already) */
}
