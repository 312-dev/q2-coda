/* What the keyboards share (ui/kb.h): the characters they type, and which of them a text entry opens. */
#include <string.h>

#include "kb.h"

const char *const kb_layer_chars[KB_LAYERS] = { "abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "0123456789",
                                                "!@#$%&*-_.?/+=:;,'\"()[]{}<>^~`\\|" };
const char *const kb_layer_names[KB_LAYERS] = { "abc", "ABC", "123", "#+=" };

/* The kinds by the Keyboard setting's number (KB_KIND_*, config.c config_keyboard); one not built yet is the letter
 * strip. */
static const kb_kind *const kinds[KB_KINDS] = { [KB_KIND_STRIP] = &kb_strip };
static int forced = -1; /* --keyboard's, over the setting */

int kb_force(const char *name) {
    for (int i = 0; i < KB_KINDS; ++i)
        if (kinds[i] && !strcmp(name, kinds[i]->name)) return forced = i, 1;
    return 0;
}
const kb_kind *kb_current(void) {
    const kb_kind *k = kinds[forced >= 0 ? forced : config_keyboard()];
    return k ? k : &kb_strip;
}
int entry_kb_top(void) { return kb_current()->top; }
