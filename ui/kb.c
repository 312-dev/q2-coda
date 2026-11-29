/* What the keyboards share (ui/kb.h): the characters they type, and which of them a text entry opens. */
#include <string.h>

#include "kb.h"

const char *const kb_layer_chars[KB_LAYERS] = { "abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "0123456789",
                                                "!@#$%&*-_.?/+=:;,'\"()[]{}<>^~`\\|" };
const char *const kb_layer_names[KB_LAYERS] = { "abc", "ABC", "123", "#+=" };

/* The kinds by the Keyboard setting's number (KB_KIND_*, config.c config_keyboard); one not built yet is the letter
 * strip. */
static const kb_kind *const kinds[KB_KINDS] = { [KB_KIND_QWERTY] = &kb_qwerty, [KB_KIND_GROUPS] = &kb_groups, [KB_KIND_RING] = &kb_ring, [KB_KIND_STRIP] = &kb_strip };
static int forced = -1; /* --keyboard's, over the setting */
const char *kb_trace_file;
int kb_strip_thin;

int kb_force(const char *name) {
    if (!strcmp(name, "auto")) return forced = -1, 1; /* the setting's again */
    for (int i = 0; i < KB_KINDS; ++i)
        if (kinds[i] && !strcmp(name, kinds[i]->word)) return forced = i, 1;
    return 0;
}
const kb_kind *kb_current(void) {
    const kb_kind *k = kinds[forced >= 0 ? forced : config_keyboard()];
    return k ? k : &kb_strip;
}

int kb_built(int kind) { return kind >= 0 && kind < KB_KINDS && kinds[kind] != 0; }

/* A key's sound (docs/ui-rewrite.md#text-entry, "Key sounds"): a tick, never a beep, its pitch and length by what the
 * key is. A character's is 4 ms near 2 kHz, one of nine pitches 25 Hz apart from 1900 to 2100 Hz picked by the key
 * (the same key the same pitch), so a word typed is not one note repeated; the erase key's is the lowest, the
 * space's a little over a letter's and the return key's the highest, the order of Android's own key press sounds
 * with half their intervals, all under the buzzer's harsh band. Silent with Key Sounds off. Asked of the pipe as
 * "tick HZ MS" where its reader says it has the word (today's Vamp's payload: tick=1 in its status file; VampOS's
 * q2gate: the word tick in its words file, api_gate_ticks), which sounds it by the Clicker's route, so the Clicker Off is silent there; where it has not, the press's
 * ordinary click instead. */
static const struct {
    short hz, ms;
} ticks[] = { [UI_TICK_KEY] = { 1900, 4 }, [UI_TICK_SPACE] = { 2260, 6 }, [UI_TICK_ERASE] = { 1340, 7 }, [UI_TICK_RETURN] = { 2700, 6 } };
#define TICK_STEPS 9
#define TICK_STEP_HZ 25
void ui_keytick(int kind, int key) {
    char has[4];
    if (!config_keysound() || kind < 0 || kind > UI_TICK_RETURN) return;
    if (!api_gate_ticks() && (!status_told_value("tick", has, sizeof has) || has[0] != '1')) {
        ui_click(1);
        return;
    }
    int hz = ticks[kind].hz;
    if (kind == UI_TICK_KEY) hz += (key < 0 ? 0 : key * 7 % TICK_STEPS) * TICK_STEP_HZ;
    player_tick(hz, ticks[kind].ms);
}
