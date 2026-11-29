/* Smart Awake on Vamp OS ([IPOD] KEEPLIT, on unless chosen 0, as patch/nav/now_playing.c keep_lit_poll reads it;
 * docs/ipod.md#display-settings): while a song plays with its lyrics in front (page_lyrics.c) or Now Playing's About
 * (page_about.c), the screen lit, q2ui tells Q2SYS/1 `awake` once a second, a use as a key press is, so the screen off
 * time starts again (VampOS's docs/platform/system.md; q2sysd's The screen off time). Paused, or on any other page, the
 * screen times out as usual. Today's Vamp has no Q2SYS/1 (api_sys_has says none), so this sends nothing there.
 * ponytail: today's payload also holds the full-screen art and a guest's Now Playing lit; q2ui has no full-screen art
 * yet, and the guest's page is not held here. */
#include <string.h>

#include "q2ui.h"

void awake_step(void) {
    static uint64_t sent_at;
    const char *top = ui_top_name();
    if (!config_smart_awake() || !now_get()->playing || (strcmp(top, "lyrics") && strcmp(top, "npabout")) ||
        api_screen_dark() != 0 || !api_sys_has("awake"))
        return;
    uint64_t t = ui_time();
    if (!sent_at || t - sent_at >= 1000000u) {
        if (api_sys_send("awake")) return;
        sent_at = t;
    }
    ui_wake_ms((unsigned)((sent_at + 1000000u - t) / 1000u) + 1); /* the next second's, with no input to wake for it */
}
