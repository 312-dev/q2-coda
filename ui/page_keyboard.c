/* Settings > General > Keyboard (docs/ui-rewrite.md#text-entry): which keyboard a text entry opens, and whether its
 * keys sound. The kinds q2ui has (ui/kb.c), each with a small drawing of itself leading its row and a line of what
 * it is while the wheel is on it, the one set ticked; then Key Sounds, a switch. A choice goes down q2ui's pipe
 * ("set keyboard N", N a KB_KIND_*; "set keysound 0|1": ui/player.c player_set), which today's Vamp's payload
 * (patch/control_center.c q2ui_cc_set) and VampOS's q2gate write to config.ini as [Q2POD] KEYBOARD and KEYSOUND; the
 * row and the next text entry have it at once (config_keyboard_set), the file's word after. */
#include <stdlib.h>

#include "kb.h"
#include "q2ui.h"

static const char *const titles[KB_KINDS] = { "QWERTY", "Groups", "Ring", "Strip" };
static const char *const says[KB_KINDS] = { "Tap the letters. The wheel fixes the last one.",
                                            "Tap a group again for its next letter.", "The wheel is the alphabet.",
                                            "Turn to a letter and press." };
static int kinds[KB_KINDS], n_kinds; /* the kinds built, in the setting's order */

/* A kind's drawing, 20 px, white where it is inked (a row inks its icon as its text): QWERTY three rows of keys;
 * Groups two rows of four blocks; the Ring a ring with a mark on it; the Strip a pill with a lit cell. */
static const image_t *drawing(int kind) {
    static image_t *made[KB_KINDS];
    if (made[kind]) return made[kind];
    image_t *im = made[kind] = image_new(20, 20);
#define DOT(x, y) im->px[(y) * 20 + (x)] = 0xffffffff
#define BOX(x0, y0, w, h)                                 \
    do {                                                  \
        for (int y_ = (y0); y_ < (y0) + (h); ++y_)        \
            for (int x_ = (x0); x_ < (x0) + (w); ++x_) DOT(x_, y_); \
    } while (0)
    if (kind == KB_KIND_QWERTY) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 5 - (r == 2); ++c) BOX(1 + c * 4 + (r == 1 ? 1 : r == 2 ? 2 : 0), 4 + r * 5, 3, 3);
    } else if (kind == KB_KIND_GROUPS) {
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 4; ++c) BOX(1 + c * 5, 4 + r * 7, 4, 5);
    } else if (kind == KB_KIND_RING) {
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 20; ++x) {
                int d = (2 * x - 19) * (2 * x - 19) + (2 * y - 19) * (2 * y - 19); /* four times the distance squared */
                if (d <= 18 * 18 && d >= 13 * 13) DOT(x, y);
            }
        BOX(8, 0, 4, 5);
    } else {
        BOX(2, 7, 16, 6);
        BOX(0, 8, 2, 4);
        BOX(18, 8, 2, 4);
        for (int y = 9; y < 11; ++y)
            for (int x = 6; x < 9; ++x) im->px[y * 20 + x] = 0;
    }
#undef BOX
#undef DOT
    return im;
}

static int count(void *ctx) { return (void)ctx, n_kinds + 1; }
static void row(void *ctx, int i, ui_row *out) {
    (void)ctx;
    if (i == n_kinds) {
        out->title = "Key Sounds", out->flags = ROW_SWITCH | (config_keysound() ? ROW_ON : 0);
        out->caption = "A tick as each key is typed, by the Clicker's setting.";
        return;
    }
    int kind = kinds[i];
    out->title = titles[kind], out->caption = says[kind], out->icon = drawing(kind);
    out->flags = kind == config_keyboard() ? ROW_CHECK : 0;
}
static void chosen(void *ctx, int i) {
    (void)ctx;
    if (i == n_kinds) {
        int on = !config_keysound();
        if (!player_set("keysound", on)) config_keysound_set(on);
    } else if (kinds[i] != config_keyboard() && !player_set("keyboard", kinds[i]))
        config_keyboard_set(kinds[i]);
    list_rows_changed();
    ui_mark_all();
}
void keyboard_push(void) {
    n_kinds = 0;
    for (int k = 0; k < KB_KINDS; ++k)
        if (kb_built(k)) kinds[n_kinds++] = k;
    ui_source src = { .count = count, .row = row, .chosen = chosen, .name = "keyboard" };
    ui_push(&list_page, &src);
    for (int i = 0; i < n_kinds; ++i)
        if (kinds[i] == config_keyboard()) ui_select_top(i);
}
