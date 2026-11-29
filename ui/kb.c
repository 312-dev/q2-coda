/* What the keyboards share (ui/kb.h): the characters they type, and which of them a text entry opens. */
#include <string.h>

#include "kb.h"

const char *const kb_layer_chars[KB_LAYERS] = { "abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "0123456789",
                                                "!@#$%&*-_.?/+=:;,'\"()[]{}<>^~`\\|" };
const char *const kb_layer_names[KB_LAYERS] = { "abc", "ABC", "123", "#+=" };

/* The kinds by the Keyboard setting's number (KB_KIND_*, config.c config_keyboard); one not built yet is the letter
 * strip. */
static const kb_kind *const kinds[KB_KINDS] = { [KB_KIND_QWERTY] = &kb_qwerty, [KB_KIND_STRIP] = &kb_strip };
static int forced = -1; /* --keyboard's, over the setting */
const char *kb_trace_file;

int kb_force(const char *name) {
    for (int i = 0; i < KB_KINDS; ++i)
        if (kinds[i] && !strcmp(name, kinds[i]->word)) return forced = i, 1;
    return 0;
}
const kb_kind *kb_current(void) {
    const kb_kind *k = kinds[forced >= 0 ? forced : config_keyboard()];
    return k ? k : &kb_strip;
}
int entry_kb_top(int mode) {
    kb_place p;
    kb_current()->place(mode, &p);
    return p.top;
}

/* ponytail: a key press sounds as any press does until the pitched tick is built (the key sounds' stage) */
void ui_keytick(int kind, int key) {
    (void)kind, (void)key;
    ui_click(1);
}
