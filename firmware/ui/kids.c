/*
 * kids.c -- the kids mode's screen (docs: KINDERMODUS.md): pictures and no text, a child browses with
 * the buttons. The card carousel: every folder of /Internal/KAARTEN is a card, its cover112.rgb the
 * picture; BACK and MENU step to the previous and the next card. No cards: a dashed card outline with
 * a plus sign. In the kids overlay (OVL_TEXT tags: the file stays link-time optimised), through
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

#include "drivers/clock.h"
#include "drivers/display.h"
#include "services/dirlist.h"
#include "services/fs.h"
#include "services/input.h"
#include "services/log.h"
#include "services/ovl.h"
#include "theme/theme.h"
#include "ui/frame.h"
#include "ui/nav.h"
#include "ui/ui.h"

#define CARD_X 104
#define CARD_Y 20
#define CARD_S 112                       /* the card is square */
#define DASH_ON 8
#define DASH_PERIOD 14
#define LINE 2
#define PARENT_EXIT_MS 3000u
#define CARDS_DIR "/Internal/KAARTEN"
#define COVER_NAME "cover112.rgb"
#define MAX_CARDS 24
#define DIM_A 11                         /* a dimmed card: 11/32 (35 %) card, the rest background */
#define DOT_Y 150
#define DOT_H 6
#define BAR_H 20                         /* the parent exit's bar (the header's rows) */

static uint8_t s_n;                      /* cards */
static uint8_t s_sel;                    /* the card in the middle */
static uint8_t s_gen;                    /* g_dl_gen of our listing */
static uint8_t s_ok;                     /* the listing is of KAARTEN (0: scan it) */
static uint8_t s_bar;                    /* the exit bar's fill, in 100 ms steps */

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

/* ---- the cards -------------------------------------------------------------------------------- */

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

/* One card: arg = card index | dim << 5 | (x + 64) << 6. Its cover112.rgb is streamed from the file as
 * each band is drawn (no picture in RAM; as ui/nav.c's album grid); a folder without a usable one gets
 * the tile. Corners in the background colour; dimmed: mixed toward it. */
OVL_TEXT(kids) static void card_band(const display_band_t *b)
{
    uint16_t rows[ROWS_AT_ONCE * CARD_S];
    int idx = (int)(b->arg & 31u), dim = (int)(b->arg >> 5 & 1u), x0 = (int)(b->arg >> 6) - 64;
    uint16_t bg = T->background, col;
    const char *name = dirlist_name(idx);
    uint32_t h = 2166136261u;
    char path[160];
    fs_file_t *f;
    int have = 0;                        /* the cover rows of the current go are in rows[] */

    for (const char *c = name; *c; c++)
        h = (h ^ (uint8_t)*c) * 16777619u;
    col = k_hues[h >> 16 & 7u];
    snprintf(path, sizeof path, CARDS_DIR "/%s/" COVER_NAME, name);
    f = fs_open_read(path);
    if (f && (fs_file_size(f) != CARD_S * CARD_S * 2 || fs_seek(f, (long)(b->ya - CARD_Y) * CARD_S * 2) < 0)) {
        fs_close(f);
        f = NULL;
    }
    for (int y = b->ya; y <= b->yb; y++) {
        uint16_t *row = b->band + (y - b->band_y) * DISPLAY_W;
        int ly = y - CARD_Y, r = ly < 8 ? ly : ly >= CARD_S - 8 ? CARD_S - 1 - ly : 8;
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
            row[x] = dim ? blend(p, bg, DIM_A) : p;
        }
    }
    if (f)
        fs_close(f);
}

OVL_TEXT(kids) static void card_at(int idx, int x, int dim)
{
    display_custom(x, CARD_Y, x + CARD_S - 1, CARD_Y + CARD_S - 1, card_band,
                   (uint32_t)idx | (uint32_t)dim << 5 | (uint32_t)(x + 64) << 6, 1);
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

OVL_TEXT(kids) void kids_draw(void)
{
    ui_fill(0, 0, DISPLAY_W, DISPLAY_H, T->background);
    cards_need();
    if (!s_ok)
        return;                          /* (the computer has the disk) */
    if (!s_n) {
        no_cards();
    } else {
        int n = s_n, w = 12 * (n - 1) + 16;

        if (n > 1) {                     /* (two cards: the other one on both sides) */
            card_at((s_sel + n - 1) % n, -40, 1);
            card_at((s_sel + 1) % n, DISPLAY_W - 72, 1);
        }
        card_at(s_sel, CARD_X, 0);
        display_custom((DISPLAY_W - w) / 2, DOT_Y, (DISPLAY_W - w) / 2 + w - 1, DOT_Y + DOT_H - 1, dots_band,
                       (uint32_t)s_sel, 0);
    }
    if (s_layer_at) {                    /* the parent exit: a bar over the top, MENU's hold filling it */
        uint32_t held = input_held_ms(KEY_MENU);

        ui_fill(0, 0, DISPLAY_W, BAR_H, T->keybar_bg);
        ui_fill(0, BAR_H - 2, (int)((held < PARENT_EXIT_MS ? held : PARENT_EXIT_MS) * DISPLAY_W / PARENT_EXIT_MS), 2,
                T->accent);
    }
}

/* BACK: the previous card, MENU: the next, round the ring. */
OVL_TEXT(kids) void kids_key(const input_event_t *ev)
{
    if (ev->gesture != IG_TAP || (ev->key != KEY_BACK && ev->key != KEY_MENU))
        return;
    cards_need();
    if (s_n < 2)
        return;
    s_sel = (uint8_t)(ev->key == KEY_MENU ? (s_sel + 1) % s_n : (s_sel + s_n - 1) % s_n);
    ui_invalidate_all();
}

/* The parent exit: the shortcut layer is up (VOL+ held, then VOL-) and MENU is held for 3 s. The layer
 * would close after 2 s: it stays while MENU is down. The bar's fill grows every 100 ms. */
OVL_TEXT(kids) void kids_tick(void)
{
    uint32_t held = input_held_ms(KEY_MENU);
    uint8_t step = (uint8_t)(!s_layer_at ? 0 : held < PARENT_EXIT_MS ? held / 100u : PARENT_EXIT_MS / 100u);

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
    log_printf("kids: parent exit");
    nav_home();
}
