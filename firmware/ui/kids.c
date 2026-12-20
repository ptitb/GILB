/*
 * kids.c -- the kids mode's screen (docs: KINDERMODUS.md): pictures and no text, a child browses with
 * the buttons. Step 2 draws the "no cards" screen only: a dashed card outline with a plus sign. In the
 * kids overlay (OVL_TEXT tags: the file stays link-time optimised), through startup/ap_ovl.c's gates
 * ap_kids_draw / ap_kids_key / ap_kids_tick. The mode itself (g_kids) is ui/nav.c's.
 */
#include <stddef.h>
#include <stdint.h>

#include "drivers/clock.h"
#include "drivers/display.h"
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

/* A dashed line of len px along x (horizontal) or y, LINE px thick. */
static void dashed(int x, int y, int len, int horizontal, uint16_t c)
{
    for (int o = 0; o < len; o += DASH_PERIOD) {
        int n = len - o < DASH_ON ? len - o : DASH_ON;

        if (horizontal)
            ui_fill(x + o, y, n, LINE, c);
        else
            ui_fill(x, y + o, LINE, n, c);
    }
}

OVL_TEXT(kids) void kids_draw(void)
{
    uint16_t c = T->divider;

    ui_fill(0, 0, DISPLAY_W, DISPLAY_H, T->background);
    dashed(CARD_X, CARD_Y, CARD_S, 1, c);
    dashed(CARD_X, CARD_Y + CARD_S - LINE, CARD_S, 1, c);
    dashed(CARD_X, CARD_Y, CARD_S, 0, c);
    dashed(CARD_X + CARD_S - LINE, CARD_Y, CARD_S, 0, c);
    ui_fill(CARD_X + CARD_S / 2 - 3, CARD_Y + CARD_S / 2 - 20, 6, 40, c);     /* the plus */
    ui_fill(CARD_X + CARD_S / 2 - 20, CARD_Y + CARD_S / 2 - 3, 40, 6, c);
}

OVL_TEXT(kids) void kids_key(const input_event_t *ev)
{
    (void)ev;                            /* nothing to browse yet */
}

/* The parent exit: the shortcut layer is up (VOL+ held, then VOL-) and MENU is held for 3 s. The layer
 * would close after 2 s: it stays while MENU is down. */
OVL_TEXT(kids) void kids_tick(void)
{
    uint32_t held = input_held_ms(KEY_MENU);

    if (!s_layer_at || !held)
        return;
    s_layer_at = time_stamp(time_ms());
    if (held < PARENT_EXIT_MS)
        return;
    s_layer_at = 0;
    frame_layer(NULL);
    g_kids = 0;                          /* (g_cfg.kids stays: kids mode again at the next power-on) */
    g_idle = 0;
    log_printf("kids: parent exit");
    nav_home();
}
