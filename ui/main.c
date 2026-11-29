/* q2ui's start: options, the library, the panel, the first page, then the loop (ui.c).
 *
 *     q2ui [--db FILE] [--catalogue FILE] [--fb FILE] [--input DIR] [--fonts DIR] [--icons DIR]
 *          [--limit N] [--motion 0|1] [--wheel-scroll follow|tick] [--touch-slop N] [--touch-catchup on|off]
 *          [--edge-give F] [--living 0|1] [--living-fps N] [--reduce-motion] [--light]
 *          [--panel-bits 8|6|5|565]
 *          [--panel-mode 24|keep] [--panel-mem FILE]
 *          [--text awtk] [--page home|songs|now|lyrics|depth|gallery|card|coverflow] [--stats FILE] [--bench] [--pan-blocks]
 *          [--frame-log N] [--fb-flush 0|1|2] [--script FILE]
 *          [--trace FILE] [--clock HH:MM] [--state FILE] [--cmdq FIFO] [--ctl FD] [--playlist FILE]
 *          [--backlight DIR] [--ask FILE] [--now FILE] [--cover FILE] [--power DIR] [--wifi FILE]
 *          [--wireless FILE] [--told FILE] [--networks FILE]
 *          [--bt-devices FILE] [--bt-limits FILE] [--car FILE] [--art DIR] [--config FILE] [--card DIR]
 *          [--notices SOCKET] [--apps FILE] [--app-card DIR] [--app-socks DIR] [--then now|app.ID]
 *          [--api auto|demo|vamp] [--api-dir DIR]
 *
 * --catalogue is the server library's (default /mnt/mmc/.q2pod/catalogue.db; "" for none): its
 * songs are listed with the card's, as the Library lists them. --panel-bits is the depth of the
 * link to the glass, which every frame is dithered down to (docs/ui-rewrite.md#gradients);
 * --panel-mode keep leaves the panel in the 16-bit mode stock set (ui/panel.c puts it in 24
 * otherwise), and --panel-mem is a file standing in for the registers, for a test. kill -HUP
 * makes q2ui start itself again in place, so this file's options, or a newer q2ui put at the
 * same path, take effect with no restart of the Q2.
 * --living 0 leaves the selected row's cells out (ui/list.c live), --living-fps their frame rate.
 * --page depth is the card that finds it by eye; gallery and card are the toolkit's examples
 * (ui/page_gallery.c); coverflow is Cover Flow (ui/page_coverflow.c), for the bench and a script; games is Games'
 * chooser over Home (ui/page_games.c). --text awtk lays text out on whole pixels, as
 * demo does, for comparing screens.
 *
 * Options also come from /mnt/data/q2ui.args (one line), as demo starts it with none
 * (patch/q2ui_gate.c). Return on the first page ends it, and demo has the screen again. demo also
 * ends it, by a signal, when a window of its own must be seen, and starts it again after: so the
 * pages it had open and each one's row are kept in --state (a file in /tmp: gone at a restart)
 * each time it comes to rest, and a start within STATE_FRESH_S of that opens them again. --cmdq and --playlist are
 * the player's queue and list file (ui/player.c), --api which side the player is spoken to on: auto (the default)
 * Vamp OS's services when --api-dir (/run/vamp) is there, else demo's queue and files, demo always them, vamp
 * the services (ui/api.c), --ctl the open fd of the pipe demo takes settings
 * from (demo passes it; patch/q2ui_gate.c), --now what plays and --cover the cover's file while
 * demo names none (ui/now.c), --ask the file a page of demo's is asked for in (ui_demo_page), --backlight the
 * folder whose state says the screen is dark, --power, --wifi and --wireless where the status
 * row reads the battery and Wi-Fi, --told the file demo says the rest of its states in
 * (ui/status.c), --networks and --bt-devices the ones it lists Wi-Fi's networks and Bluetooth's devices in
 * (ui/page_wifi.c, ui/page_bluetooth.c), --bt-limits today's file of the Bluetooth devices' Volume Limits and
 * Curves, which Settings > Bluetooth sets on VampOS when Q2BT/1 has no `limit` and `curve` words
 * (/mnt/data/q2-btvollimit), --car the file q2gate says Car Remote's state in on VampOS (/tmp/q2ui.car,
 * ui/page_carremote.c), --art the folder of Cover Flow's album thumbnails (ui/art.c), --config demo's
 * config.ini, read for Light Mode, Reduce Motion and the song rows' options (ui/config.c), --card the card About measures and the Library looks on for its Podcasts and Audiobooks folders
 * (ui/page_general.c), --library-order the Library's order from demo's Edit Library
 * (ui/page_library.c), --home-order Home's from its Edit Home (ui/page_home.c), --durations demo's cache of
 * the songs' lengths (ui/lib.c), --notices where Q2UI/1 is served ("" for nowhere) and --apps and --app-card where
 * a caller's app is found to name it on the card (ui/notice.c), the card's apps being Streaming's rows too
 * (ui/page_stream.c), and --app-socks the folder of their browse sockets (/tmp: ui/q2spot.c); a test names its own.
 * --games is the folder of the games' saves (/mnt/data: ui/game_host.c), --games-icons their rows' icons
 * (/usr/share/q2games/icons: ui/page_games.c), --games-seed a fixed seed for their levels and deals (a test's).
 * --keyboard strip|qwerty|groups|ring|auto holds a text entry's keyboard on that kind whatever the Keyboard setting
 * says (auto: the setting's; ui/kb.c), --ring-top N says which of the wheel's places is at twelve o'clock (kb_ring.c),
 * --strip-thin on|off (off) thins Search's letter strip to the letters that can follow the text (kb_strip.c),
 * and --kb-trace FILE appends each touch a keyboard commits, never a password's, for tuning its touch model
 * (ui/kb_qwerty.c).
 * --then now opens Now Playing over the pages come back to: the gate's, when the page of demo's
 * that q2ui left for ended on demo's Now Playing (a Search result played; patch/q2ui_gate.c). --then app.ID opens
 * card app ID's page over them (ui/page_app.c), a test's way in until Streaming opens it.
 *
 * --frame-log N keeps the last N frames shown in the stats (frame_log_*: each one's time since the one before, its
 * list's scroll, q2ui.h's FRAME_* flags, its work time, the glyphs it made, the slowest one's time, the major page faults since the frame before, its pan's time, the refresh wait
 * included, the loop's own work before it: its watches' readers and the once-a-second stats write, the minor page faults since the frame before, and for a frame whose own cost went over a refresh the phase
 * that took longest: q2ui.h's SLOW_*, 0 for a frame that did not) and reads the panel's shown page back before each turn (fb_overlaps);
 * --stall loop|input|step|draw|swap MS makes that phase of every pass MS longer (a host test of that cause);
 * SIGUSR2 (and a script's `stats reset`) start the stats and the frame log again, so a measurement covers its own window;
 * --fb-flush 1 msyncs the page turned onto before its pan, 2 writes the CPU's data cache back over it (MIPS).
 * --pan-blocks makes a panel file's pan wait for the refresh, as the Q2's FBIOPAN_DISPLAY does (a host
 * test of the stats; a real panel's pan is its own).
 * --bench draws and turns frames without the panel's wait and writes their CPU time to the stats
 * file. --script runs a file of input on a clock of its own, a frame every 1/60 s whatever the
 * machine's speed, for tests and recordings (docs/ui-rewrite.md#scripts); --trace writes a line
 * a frame of the list's motion (or the top page's own, ui_page.trace) while it runs, and --clock fixes the status row's clock so two
 * runs give the same picture. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "q2ui.h"

#define FRAME_US 16667u

static struct {
    const char *db, *catalogue, *fb, *input, *fonts, *stats, *script, *trace, *page, *state, *ask, *then;
    int limit, bench, bits;
} opt = { "/mnt/data/database.db",
          "/mnt/mmc/.q2pod/catalogue.db",
          "/dev/fb0",
          "/dev/input",
          "/release/assets/default/raw/fonts",
          "/tmp/q2ui-stats.json", /* tmpfs: /mnt/data is the internal flash, UBIFS mounted sync */
          0,
          0,
          "home",
          "/tmp/q2ui.state",
          "/tmp/q2ui.open",
          0,
          0,
          0,
          6 }; /* the Q2's panel shows 6 bits a channel or fewer (docs/ui-rewrite.md#gradients) */
static unsigned open_ms, first_ms;
static char bench_json[2048];

static void parse(int argc, char **argv) {
    for (int i = 0; i < argc; ++i) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--db"))
            opt.db = v, ++i;
        else if (!strcmp(a, "--catalogue"))
            opt.catalogue = v, ++i;
        else if (!strcmp(a, "--fb"))
            opt.fb = v, ++i;
        else if (!strcmp(a, "--input"))
            opt.input = v, ++i;
        else if (!strcmp(a, "--fonts"))
            opt.fonts = v, ++i;
        else if (!strcmp(a, "--icons"))
            icon_dir = v, ++i;
        else if (!strcmp(a, "--stats"))
            opt.stats = v, ++i;
        else if (!strcmp(a, "--script"))
            opt.script = v, ++i;
        else if (!strcmp(a, "--trace"))
            opt.trace = v, ++i;
        else if (!strcmp(a, "--page"))
            opt.page = v, ++i;
        else if (!strcmp(a, "--state"))
            opt.state = v, ++i;
        else if (!strcmp(a, "--ask"))
            opt.ask = v, ++i;
        else if (!strcmp(a, "--now"))
            now_file = v, ++i;
        else if (!strcmp(a, "--cover"))
            now_cover_file = v, ++i;
        else if (!strcmp(a, "--api"))
            api_choice = v, ++i;
        else if (!strcmp(a, "--api-dir"))
            api_dir = v, ++i;
        else if (!strcmp(a, "--cmdq"))
            player_queue = v, ++i;
        else if (!strcmp(a, "--ctl"))
            player_ctl = atoi(v), ui_clicker = player_click, ++i;
        else if (!strcmp(a, "--playlist"))
            player_list = v, ++i;
        else if (!strcmp(a, "--backlight"))
            ui_backlight = v, ++i;
        else if (!strcmp(a, "--power"))
            status_power = v, ++i;
        else if (!strcmp(a, "--wifi"))
            status_wifi = v, ++i;
        else if (!strcmp(a, "--wireless"))
            status_wireless = v, ++i;
        else if (!strcmp(a, "--told"))
            status_told = v, ++i;
        else if (!strcmp(a, "--networks"))
            wifi_networks_file = v, ++i;
        else if (!strcmp(a, "--bt-devices"))
            bt_devices_file = v, ++i;
        else if (!strcmp(a, "--car"))
            car_file = v, ++i;
        else if (!strcmp(a, "--bt-limits"))
            bt_limits_file = v, ++i;
        else if (!strcmp(a, "--art"))
            art_dir = v, ++i;
        else if (!strcmp(a, "--config"))
            config_file = v, ++i;
        else if (!strcmp(a, "--library-order"))
            library_order_file = v, ++i;
        else if (!strcmp(a, "--durations"))
            lib_durations_file = v, ++i;
        else if (!strcmp(a, "--home-order"))
            home_order_file = v, ++i;
        else if (!strcmp(a, "--games"))
            games_dir = v, ++i;
        else if (!strcmp(a, "--games-icons"))
            games_icons = v, ++i;
        else if (!strcmp(a, "--games-seed"))
            games_seed = (unsigned)strtoul(v, 0, 0), ++i;
        else if (!strcmp(a, "--then"))
            opt.then = v, ++i;
        else if (!strcmp(a, "--gate-words")) /* where q2gate says which pipe words it takes (api.c gate_ticks) */
            api_gate_words = v, ++i;
        else if (!strcmp(a, "--ring-top")) /* the wheel's place at twelve o'clock, for the Ring keyboard (kb_ring.c) */
            ring_top = atoi(v), ++i;
        else if (!strcmp(a, "--kb-trace")) /* each touch a keyboard commits, appended (kb_qwerty.c trace_tap): a tuning aid */
            kb_trace_file = v, ++i;
        else if (!strcmp(a, "--strip-thin")) { /* Search's letter strip without the letters that cannot follow the text (kb_strip.c) */
            if (strcmp(v, "on") && strcmp(v, "off")) return fprintf(stderr, "q2ui: --strip-thin takes on or off\n"), 2;
            kb_strip_thin = !strcmp(v, "on"), ++i;
        }
        else if (!strcmp(a, "--keyboard")) { /* a text entry's keyboard, over the Keyboard setting (kb.c) */
            if (!kb_force(v)) return fprintf(stderr, "q2ui: no keyboard named %s\n", v), 2;
            ++i;
        }
        else if (!strcmp(a, "--notices"))
            notice_socket = v, ++i;
        else if (!strcmp(a, "--apps"))
            notice_apps = v, ++i;
        else if (!strcmp(a, "--app-card"))
            notice_card = v, ++i;
        else if (!strcmp(a, "--app-socks"))
            q2spot_dir = v, ++i;
        else if (!strcmp(a, "--card"))
            general_card = v, ++i;
        else if (!strcmp(a, "--limit"))
            opt.limit = atoi(v), ++i;
        else if (!strcmp(a, "--motion"))
            list_motion = atoi(v) != 0, ++i;
        else if (!strcmp(a, "--wheel-scroll"))
            list_wheel_follow = strcmp(v, "tick") != 0, ++i;
        else if (!strcmp(a, "--touch-slop"))
            list_touch_slop = atoi(v) > 0 ? atoi(v) : 1, ++i;
        else if (!strcmp(a, "--touch-catchup"))
            list_touch_catchup = !strcmp(v, "on"), ++i;
        else if (!strcmp(a, "--edge-give"))
            list_edge_give = (float)atof(v), ++i;
        else if (!strcmp(a, "--living"))
            list_living = atoi(v) != 0, ++i;
        else if (!strcmp(a, "--living-fps"))
            list_living_fps = atoi(v), ++i;
        else if (!strcmp(a, "--panel-bits"))
            opt.bits = atoi(v), ++i;
        else if (!strcmp(a, "--panel-mode"))
            panel_keep = !strcmp(v, "keep"), ++i;
        else if (!strcmp(a, "--panel-mem"))
            panel_mem = v, panel_base = 0, ++i;
        else if (!strcmp(a, "--text"))
            text_whole = !strcmp(v, "awtk"), ++i;
        else if (!strcmp(a, "--clock"))
            status_clock_fixed(v), ++i;
        else if (!strcmp(a, "--clock-at"))
            status_clock_at(atol(v)), ++i;
        else if (!strcmp(a, "--reduce-motion"))
            ui_reduce_motion = config_motion_forced = 1;
        else if (!strcmp(a, "--light"))
            ui_light = config_light_forced = 1;
        else if (!strcmp(a, "--bench"))
            opt.bench = 1;
        else if (!strcmp(a, "--pan-blocks"))
            fb_pan_blocks = 1;
        else if (!strcmp(a, "--stall") && i + 2 < argc) { /* PHASE MS: a host test's slow frame (--frame-log's slow) */
            static const char *const phases[] = { "", "loop", "input", "step", "draw", "swap" };
            for (int p = 1; p <= SLOW_SWAP; ++p)
                if (!strcmp(v, phases[p])) ui_stall_phase = p;
            ui_stall_us = (unsigned)atoi(argv[i + 2]) * 1000u;
            i += 2;
        }
        else if (!strcmp(a, "--frame-log")) {
            unsigned n = (unsigned)atoi(v);
            ++i;
            if (n && n <= 4096 && (ui_frame_log = calloc(n, sizeof *ui_frame_log))) ui_frame_log_n = n, fb_check_page = 1;
        } else if (!strcmp(a, "--lcd-site"))
            fb_lcd_site = v, ++i;
        else if (!strcmp(a, "--fb-flush"))
            fb_flush = atoi(v), ++i;
    }
}
/* /mnt/data/q2ui.args: the same options, kept for the process's life */
static void parse_file(const char *path) {
    static char line[512];
    static char *args[32];
    FILE *f = fopen(path, "r");
    int n = 0;
    if (!f) return;
    if (fgets(line, sizeof line, f))
        for (char *t = strtok(line, " \t\r\n"); t && n < 32; t = strtok(0, " \t\r\n"))
            args[n++] = t;
    fclose(f);
    parse(n, args);
}

/* the stats file being written as the loop comes to rest (its "resting"): every frame drawn and nothing due, so what
 * it says is what the screen shows; a write while it moves (each second, a card's change) says 0 */
static int resting;
static void write_stats(void) {
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.new", opt.stats); /* whole or not at all: a reader mid-run sees the last one */
    FILE *f = fopen(tmp, "w");
    const struct ui_stats *s = &ui_stats;
    if (!f) return;
    char notices[1400], lock[300], title[256];
    notice_stats(notices, sizeof notices);
    lock_stats(lock, sizeof lock);
    size_t tn = 0; /* what plays, JSON-safe: a quote, a backslash or a control byte left out */
    for (const char *c = now_get()->title; *c && tn + 1 < sizeof title; ++c)
        if (*c != '"' && *c != '\\' && (unsigned char)*c >= 0x20) title[tn++] = *c;
    title[tn] = 0;
    /* the top page's trace line as it stands (a device check reads Now Playing's vol_shown or a list's sel from it
     * between inputs, where input_log holds only what was true at each input); its words and numbers have no quote */
    char trace[256];
    if (ui_trace(trace, sizeof trace) < 0) *trace = 0;
    for (char *c = trace; *c; ++c)
        if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = '_';
    double frames = s->frames ? (double)s->frames : 1;
    fprintf(f,
            "{\"rows\": %d, \"open_ms\": %u, \"first_frame_ms\": %u, \"frames\": %u, \"ticks\": %u,\n"
            " \"draw_us_per_frame\": %.1f, \"show_us_per_frame\": %.1f, \"draw_us_max\": %.1f, "
            "\"px_turned_per_frame\": %u, \"px_drawn_total\": %u,\n"
            " \"work_us_per_frame\": %.1f, \"work_us_max\": %llu, \"over_budget\": %u, \"cpu_over_budget\": %u, \"dropped\": %u, "
            "\"late\": %u, \"streak_max\": %u, \"refresh_us\": %u, \"glyphs_deferred\": %u,\n"
            " \"work_hist_ms\": {\"lt1\": %u, \"lt2\": %u, \"lt4\": %u, \"lt8\": %u, \"lt12\": %u, "
            "\"lt16_7\": %u, \"lt33\": %u, \"more\": %u},\n"
            " \"pan_us_per_frame\": %.1f, \"pan_us_max\": %llu, \"vsync_wait_us_per_frame\": %.1f, "
            "\"gap_hist_refreshes\": {\"r1\": %u, \"r2\": %u, \"r3\": %u, \"r4_6\": %u, \"more\": %u}, \"gaps_paused\": %u, \"gap_max_us\": %llu, \"gap_max_flags\": %u, \"start_late\": %u,\n"
            " \"latency_hist_ms\": {\"lt17\": %u, \"lt33\": %u, \"lt50\": %u, \"lt67\": %u, \"lt100\": %u, \"more\": %u}, "
            "\"latency_n\": %u, \"latency_us_mean\": %.0f, \"latency_us_max\": %llu, \"fb_checks\": %u, \"fb_overlaps\": %u,\n"
            " \"lcd_site_reads\": %u, \"lcd_site_outside\": %u, \"lcd_site_into\": %u,\n"
            " \"glyphs\": %u, \"glyph_bytes\": %u, \"glyphs_made\": %u, \"glyph_evictions\": %u, \"fallback_resident\": %d, "
            "\"motion\": %d, \"touch_slop\": %d, \"touch_catchup\": %d, \"edge_give\": %.3f, \"panel_bits\": %d, \"page\": %d,\n"
            " \"now_seq\": %u, \"now_watched\": %d, \"playing\": %d, \"paused\": %d, \"cover\": %d, \"top\": \"%s\", \"clock\": \"%s\", \"resting\": %d,\n"
            " \"api_vamp\": %d, \"api_play\": %d, \"hearts\": %d, \"liked\": %d, \"title\": \"%s\", \"trace\": \"%s\",\n %s,\n %s%s%s",
            lib_songs(), open_ms, first_ms, s->frames, s->ticks, (double)s->draw_ns / frames / 1e3,
            (double)s->show_ns / frames / 1e3, (double)s->draw_max_ns / 1e3, (unsigned)(s->px / frames), s->drawn_px,
            (double)s->work_us / frames, (unsigned long long)s->work_max_us, s->over_budget, s->cpu_over, s->dropped,
            s->late, s->streak_max, fb_refresh_us(), s->deferred, s->hist[0], s->hist[1], s->hist[2], s->hist[3],
            s->hist[4], s->hist[5], s->hist[6], s->hist[7], (double)s->pan_us / frames, (unsigned long long)s->pan_max_us,
            (double)s->wait_us / frames, s->gap_hist[0], s->gap_hist[1], s->gap_hist[2], s->gap_hist[3], s->gap_hist[4], s->gaps_paused,
            (unsigned long long)s->gap_max_us, s->gap_max_flags, s->start_late,
            s->lat_hist[0], s->lat_hist[1], s->lat_hist[2], s->lat_hist[3], s->lat_hist[4], s->lat_hist[5], s->lat_n,
            s->lat_n ? (double)s->lat_us / s->lat_n : 0.0, (unsigned long long)s->lat_max_us, s->fb_checks, s->fb_overlaps,
            s->lcd_site_reads, s->lcd_site_outside, s->lcd_site_into,
            text_stats.glyphs, text_stats.bytes,
            text_stats.made, text_stats.evictions, text_fallback_resident(), list_motion, list_touch_slop, list_touch_catchup, (double)list_edge_give, fb_bits, fb_page(), now_seq(), now_watched(),
            now_get()->playing, now_get()->paused, now_cover() != 0, ui_top_name(), status_clock(), resting, api_vamp, api_play_live(),
            now_get()->hearts, now_get()->liked, title, trace, notices, lock,
            *bench_json ? ",\n \"bench\": " : "", bench_json);
    /* the frame log, oldest first: eleven lists of the same length (q2ui.h struct ui_frame_rec) */
    static const char *const logs[] = { "dt_us", "scroll16", "flags", "work_us", "glyphs", "glyph_max_us", "faults", "pan_us", "loop_us", "slow", "minflt" };
    for (int k = 0; k < 11 && ui_frame_log_n; ++k) {
        fprintf(f, ",\n \"frame_log_%s\": [", logs[k]);
        for (unsigned i = 0, o = 0; i < ui_frame_log_n; ++i) {
            const struct ui_frame_rec *r = &ui_frame_log[(ui_frame_log_at + i) % ui_frame_log_n];
            if (!r->dt_us && !r->flags && !r->scroll16) continue; /* a slot not yet filled */
            if (k == 0) fprintf(f, "%s%u", o++ ? "," : "", r->dt_us);
            else if (k == 1) fprintf(f, r->scroll16 == INT32_MIN ? "%snull" : "%s%d", o++ ? "," : "", r->scroll16);
            else
                fprintf(f, "%s%u", o++ ? "," : "", k == 2 ? r->flags : k == 3 ? r->work_us : k == 4 ? r->glyphs : k == 5 ? r->glyph_max_us : k == 6 ? r->faults : k == 7 ? r->pan_us : k == 8 ? r->loop_us : k == 9 ? r->slow : r->minflt);
        }
        fputc(']', f);
    }
    unsigned reloads, load_ms, swap_us; /* the library read again (lib.c lib_reload) */
    lib_reload_stats(&reloads, &load_ms, &swap_us);
    fprintf(f, ",\n \"lib_generation\": %u, \"lib_reloads\": %u, \"lib_load_ms\": %u, \"lib_swap_us\": %u", lib_generation(),
            reloads, load_ms, swap_us);
    fputs(",\n \"input_log\": [", f);
    for (unsigned i = 0, o = 0; i < UI_INPUT_LOG; ++i) {
        const struct ui_input_rec *r = &ui_input_log[(ui_input_log_at + i) % UI_INPUT_LOG];
        if (!r->kind) continue;
        fprintf(f, "%s\"%c %d,%d %c ", o++ ? ", " : "", "-twkKhldmur"[r->kind < 11 ? r->kind : 0], r->x, r->y, r->by);
        for (const char *c = r->page; *c; ++c) /* a page's trace is its own words and numbers: no quote can be in it */
            fputc(*c == '"' || *c == '\\' ? '_' : *c, f);
        fputc('"', f);
    }
    fputs("]}\n", f);
    if (fclose(f) || rename(tmp, opt.stats)) remove(tmp);
}

/* Where a q2ui before this one rested, when that was a moment ago: its pages and each one's row
 * (ui_route), opened again one over another with no motion; a page it has no name for here ends
 * the route there, so Control Center, left for a page of demo's, gives back the page under it. */
#define STATE_FRESH_S 600
static void state_save(void) {
    char route[400];
    ui_route(route, sizeof route);
    FILE *f = *route ? fopen(opt.state, "w") : 0;
    if (!f) return;
    fprintf(f, "%ld %s\n", (long)time(0), route);
    fclose(f);
}
static void state_restore(void) {
    char route[400] = "";
    long at = 0;
    FILE *f = fopen(opt.state, "r");
    if (!f) return;
    int n = fscanf(f, "%ld %399s", &at, route);
    fclose(f);
    if (n != 2 || time(0) - at >= STATE_FRESH_S) return;
    int motion = list_motion, first = 1;
    list_motion = 0;
    for (char *seg = strtok(route, "/"); seg; seg = strtok(0, "/"), first = 0) {
        char *colon = strchr(seg, ':');
        if (!colon) break;
        *colon = 0;
        if (first) { /* the first page is open already: the same one, or the route is another start's */
            if (strcmp(seg, opt.page)) break;
        } else if (!ui_open_route(seg)) /* a page named in pages.c's list as reopened by a route */
            break;
        ui_select_top(atoi(colon + 1));
    }
    list_motion = motion;
}
/* --then now: Now Playing over the pages come back to, with no motion; --then app.ID: that card app's page asked for
 * over them, opening once it answers */
static void then_open(void) {
    if (opt.then && !strncmp(opt.then, "app.", 4)) {
        app_open_named(opt.then);
        return;
    }
    if (!opt.then || strcmp(opt.then, "now") || !strcmp(ui_top_name(), "now")) return;
    int motion = list_motion;
    list_motion = 0;
    ui_push(&page_now, 0);
    list_motion = motion;
}

void ui_demo_page(const char *name) {
    /* Vamp OS has no demo to open it: ending would only have runsv start q2ui again on the same page */
    if (api_vamp) {
        notice_toast("Not on VampOS yet");
        return;
    }
    FILE *f = fopen(opt.ask, "w");
    if (!f) return;
    fprintf(f, "%s\n", name);
    fclose(f);
    state_save();
    ui_quit(UI_EXIT_ASK); /* demo reads the name on this exit code (patch/q2ui_gate.c) */
}
static void at_rest(void) {
    resting = 1, write_stats(), resting = 0;
    state_save();
}

/* a question asked with the screen dark lights it, as a wake would: q2sysd's on Vamp OS, else demo's, down its pipe
 * (patch/q2ui_gate.c) */
static void wake_screen(void) {
    if (api_screen(1)) player_line("wake", 0);
}

/* Return held on any page: Control Center, unless it is on top already (a finger pulled down from the top edge is
 * page_control.c's control_pull), or the hold is a text entry's (entry_hold: its card closes its page) */
static void control_center(void) {
    char route[256];
    if (entry_hold()) return;
    ui_route(route, sizeof route);
    const char *last = strrchr(route, '/') ? strrchr(route, '/') + 1 : route;
    if (strncmp(last, "control:", 8)) control_push();
}

static void first_page(void) {
    if (!strcmp(opt.page, "home"))
        ui_push(&page_home, 0);
    else if (!strcmp(opt.page, "now"))
        ui_push(&page_now, 0);
    else if (!strcmp(opt.page, "lyrics"))
        ui_push(&page_now, 0), ui_push_still(&page_lyrics, 0); /* no slide: Now Playing has not stepped yet */
    else if (!strcmp(opt.page, "depth"))
        ui_push(&page_depth, 0);
    else if (!strcmp(opt.page, "ring"))
        ui_push(&page_ring, 0);
    else if (!strcmp(opt.page, "gallery"))
        gallery_push();
    else if (!strcmp(opt.page, "card"))
        ui_push(&page_card, 0);
    else if (!strcmp(opt.page, "coverflow"))
        coverflow_push();
    else if (!strcmp(opt.page, "games"))
        ui_push(&page_home, 0), games_push(); /* Games' chooser over Home, as Home's row opens it */
    else if (!strcmp(opt.page, "rawgame"))
        ui_push(&page_home, 0), games_raw_push(); /* the test ENG_RAW game (game_rawtest.c), over Home */
    else
        songs_push();
}

/* ---- the bench: CPU time a frame, on a clock of its own ---- */
static uint64_t fake_us = 1000000;
static void bench_note(const char *name, unsigned frames, uint64_t cpu, uint64_t draw, uint64_t show,
                       uint64_t worst, unsigned px) {
    size_t at = strlen(bench_json);
    if (!frames) return;
    snprintf(bench_json + at, sizeof bench_json - at,
             "%s\"%s\": {\"passes\": %u, \"us_per_pass\": %.1f, \"draw_us\": %.1f, \"turn_us\": %.1f, "
             "\"worst_us\": %.1f, \"px_turned\": %u}",
             at > 1 ? ", " : "", name, frames, (double)cpu / frames / 1e3, (double)draw / frames / 1e3,
             (double)show / frames / 1e3, (double)worst / 1e3, px / frames);
}
/* `ticks` ticks, `gap_us` apart, each followed by frames a refresh apart until the next is due;
 * with settle, frames go on after the last until nothing moves. */
static void bench_case(const char *name, int ticks, int dir, unsigned gap_us, int settle) {
    struct ui_stats before = ui_stats;
    uint64_t t0 = cpu_ns(), worst = 0;
    for (int i = 0; i < ticks; ++i) {
        input_t in = { IN_TICK, dir, 0, (unsigned)(fake_us / 1000u) };
        uint64_t until = fake_us + gap_us;
        for (int first = 1; fake_us < until || (settle && i == ticks - 1 && ui_moving()); first = 0) {
            uint64_t f0 = cpu_ns();
            ui_clock_fake(fake_us);
            ui_frame(&in, first);
            if (cpu_ns() - f0 > worst) worst = cpu_ns() - f0;
            fake_us += FRAME_US;
            if (!list_motion) break;
        }
        if (fake_us < until) fake_us = until;
    }
    if (name)
        bench_note(name, ui_stats.frames - before.frames, cpu_ns() - t0, ui_stats.draw_ns - before.draw_ns,
                   ui_stats.show_ns - before.show_ns, worst, ui_stats.px - before.px);
}
/* A finger dragging the list a frame at a time: down at y 280, up 4 px a frame for 50 frames, held still, lifted, and
 * the same back down, four times; every frame the rows follow it (ui/list.c list_touch). */
static void bench_drag(const char *name) {
    struct ui_stats before = ui_stats;
    uint64_t t0 = cpu_ns(), worst = 0;
    for (int round = 0; round < 4; ++round)
        for (int k = 0; k <= 52; ++k) {
            int y = round & 1 ? 80 + 4 * (k > 50 ? 50 : k) : 280 - 4 * (k > 50 ? 50 : k);
            input_t in = { !k ? IN_TOUCH_DOWN : k == 52 ? IN_TOUCH_UP : IN_TOUCH_MOVE, 0, 0, (unsigned)(fake_us / 1000u), 150, y };
            uint64_t f0 = cpu_ns();
            ui_clock_fake(fake_us);
            ui_frame(&in, 1);
            if (cpu_ns() - f0 > worst) worst = cpu_ns() - f0;
            fake_us += FRAME_US;
        }
    bench_note(name, ui_stats.frames - before.frames, cpu_ns() - t0, ui_stats.draw_ns - before.draw_ns,
               ui_stats.show_ns - before.show_ns, worst, ui_stats.px - before.px);
}
static void bench(void) {
    int rows = lib_songs(), steps = rows > 420 ? 200 : rows / 3, motion = list_motion;
    fb_vsync = 0;
    strcpy(bench_json, "{");
    /* with no motion, as phase 1 measured them: a tick on the page (two rows), a tick that
     * scrolls (the list), the whole screen */
    list_motion = 0;
    for (int k = 0; k < 20; ++k) bench_case(0, 5, 1, 1000000, 0), bench_case(0, 5, -1, 1000000, 0);
    bench_case("move", 5, 1, 1000000, 0);
    bench_case("scroll", steps, 1, 1000000, 0);
    uint64_t t0 = cpu_ns();
    for (int k = 0; k < 50; ++k) ui_mark_all(), ui_clock_fake(fake_us += FRAME_US), ui_frame(0, 0);
    size_t at = strlen(bench_json);
    snprintf(bench_json + at, sizeof bench_json - at, ", \"full_us_per_pass\": %.1f", (double)(cpu_ns() - t0) / 50 / 1e3);
    /* and as they run: every frame of a slow tick's glide, and of a fast spin */
    list_motion = 1;
    bench_case(0, 4, -1, 400000, 1);
    bench_case("glide_slow", 20, 1, 400000, 1);
    bench_case("glide_fast", 100, 1, 27000, 1);
    bench_case("glide_back", 100, -1, 27000, 1);
    bench_drag("drag");
    strcat(bench_json, "}");
    list_motion = motion;
}

/* ---- a script: input on a clock of its own (docs/ui-rewrite.md#scripts) ---- */
static FILE *trace;
static char record_dir[256];
static unsigned recorded;
static void ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    for (int i = 0; i < SCREEN_W * SCREEN_H; ++i) {
        uint8_t rgb[3] = { (uint8_t)(canvas[i] >> 16), (uint8_t)(canvas[i] >> 8), (uint8_t)canvas[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}
static void script_frame(const input_t *in, int n) {
    fake_us += FRAME_US;
    ui_clock_fake(fake_us);
    int shown = ui_frame(in, n);
    if (trace) {
        char line[320]; /* a page's own fields after the list's: a device page's head= is percent-encoded text */
        ui_trace(line, sizeof line);
        fprintf(trace, "t=%llu shown=%d %s\n", (unsigned long long)fake_us, shown, line);
        if (notice_trace(line, sizeof line)) fprintf(trace, "t=%llu %s\n", (unsigned long long)fake_us, line);
    }
    if (shown && *record_dir) {
        char path[320];
        snprintf(path, sizeof path, "%s/f%05u.ppm", record_dir, recorded++);
        ppm(path);
    }
}
static int key_code(const char *name) {
    return !strcmp(name, "centre")   ? KEY_UI_CENTRE
           : !strcmp(name, "return") ? KEY_UI_RETURN
           : !strcmp(name, "play")   ? KEY_UI_PLAY
           : !strcmp(name, "next")   ? KEY_UI_NEXT
           : !strcmp(name, "prev")   ? KEY_UI_PREV
                                     : atoi(name);
}
/* Lines: tick N | tug SHARE | key NAME | down NAME | up NAME | hold NAME | let NAME (a held key's release) | run MS | rest |
 * shot FILE | rows FILE | layout FILE (the rows in sight as laid out, list_layout_dump) |
 * captions FILE (each row's caption, a line a row, empty for none) | subs FILE (each row's second line, the same way) | record DIR | record off | plays FILE (what plays is read from FILE from here on) |
 * networks FILE and btdevices FILE (the same for demo's Wi-Fi networks and Bluetooth devices) |
 * carfile FILE (q2gate's Car Remote file is FILE from here on, as q2gate writing it anew) |
 * notice COMMAND (a Q2UI/1 command, as a connection's: its answers go to the trace, "said ...") |
 * stats reset (the stats start again, as SIGUSR2 does a running q2ui: ui_stats_reset) |
 * sleep MS (MS of real time, the script's clock stopped: a stand-in acting on its own time) |
 * api (every answer Vamp OS's services and card apps owe in, up to 2 s of real time each; ui/api.c, ui/q2spot.c) | told FILE (the status row's states) |
 * library N (Q2LIB/1's watch read, real time, until the library has been read again N times since the start or 5 s
 * have gone: then "lib gen=G songs=S" in the trace; lib.c lib_reload) |
 * touch X Y | move X Y | lift (a finger on the upright screen, as ui/input.c reads hyn_ts) |
 * swipe X0 Y0 X1 Y1 MS (a finger down, moved a frame at a time over MS, lifted) |
 * spin N DPS (N ticks, one a frame, the wheel turning at DPS degrees a second; a tick's is 0) |
 * wheel N UNITS (a finger on the wheel, then UNITS of travel a frame for N frames, clockwise when positive, read as
 * the device's events are: ticks, tugs and speed; it stays down) | wheel lift.
 * Each input goes in with the next frame. */
static void script_said(const char *line) {
    if (trace) fprintf(trace, "t=%llu said %s\n", (unsigned long long)fake_us, line);
}
static void script_side(const char *what) { /* a side key taken or its verb sent, at the script's clock (ui/sidekeys.c) */
    if (trace) fprintf(trace, "t=%llu side %s\n", (unsigned long long)fake_us, what);
}
static int script(const char *path) {
    FILE *f = fopen(path, "r");
    char line[400], arg[320];
    static int wx = 100; /* the script's thumb on the wheel (wheel N U), kept between its lines */
    int tx = 0, ty = 0, tx1, ty1, tms; /* a finger's: lift is where it last was */
    if (!f) return 2;
    fb_vsync = 0;
    if (opt.trace) trace = fopen(opt.trace, "w");
    ui_clock_fake(fake_us);
    notice_said = script_said;
    side_said = script_side;
    first_page();
    state_restore(); /* as a start does: a --state another run left is come back to */
    then_open();
    notice_socket = ""; /* a script's commands are its own lines (notice COMMAND): no socket */
    notice_open();
    script_frame(0, 0);
    while (fgets(line, sizeof line, f)) {
        unsigned ms = (unsigned)(fake_us / 1000u);
        *arg = 0;
        if (sscanf(line, "tick %319s", arg) == 1) {
            int n = atoi(arg);
            for (int i = 0; i < abs(n); ++i) {
                input_t in = { IN_TICK, n > 0 ? 1 : -1, 0, (unsigned)(fake_us / 1000u) };
                script_frame(&in, 1);
            }
        } else if (sscanf(line, "spin %d %d", &tx, &ty) == 2) {
            for (int i = 0; i < abs(tx); ++i) {
                input_t in = { IN_TICK, tx > 0 ? 1 : -1, 0, (unsigned)(fake_us / 1000u), 0, 0, ty };
                script_frame(&in, 1);
            }
        } else if (sscanf(line, "wheel %d %d", &tx, &ty) == 2) {
            for (int i = 0; i <= tx; ++i) { /* down at wx, then ty units a frame for tx frames */
                if (i) wx = ((wx - ty - 1) % 200 + 200) % 200 + 1;
                input_t in[12];
                script_frame(in, input_wheel_feed(wx, 1, (unsigned)(fake_us / 1000u), in, 12));
            }
        } else if (!strncmp(line, "wheel lift", 10)) {
            input_t in[8];
            script_frame(in, input_wheel_feed(wx, 0, (unsigned)(fake_us / 1000u), in, 8)); /* lifted where it was */
        } else if (sscanf(line, "tug %319s", arg) == 1) {
            input_t in = { IN_TUG, 0, (float)atof(arg), ms };
            script_frame(&in, 1);
        } else if (sscanf(line, "key %319s", arg) == 1) {
            input_t in[2] = { { IN_KEY_DOWN, key_code(arg), 0, ms }, { IN_KEY_UP, key_code(arg), 0, ms } };
            script_frame(&in[0], 1);
            script_frame(&in[1], 1);
        } else if (sscanf(line, "down %319s", arg) == 1 || sscanf(line, "up %319s", arg) == 1 ||
                   sscanf(line, "hold %319s", arg) == 1 || sscanf(line, "let %319s", arg) == 1) {
            int type = *line == 'd' ? IN_KEY_DOWN : *line == 'u' ? IN_KEY_UP : *line == 'h' ? IN_KEY_HOLD : IN_KEY_LET;
            input_t in = { type, key_code(arg), 0, ms };
            script_frame(&in, 1);
        } else if (sscanf(line, "touch %d %d", &tx, &ty) == 2 || sscanf(line, "move %d %d", &tx, &ty) == 2 ||
                   !strncmp(line, "lift", 4)) {
            input_t in = { *line == 't' ? IN_TOUCH_DOWN : *line == 'm' ? IN_TOUCH_MOVE : IN_TOUCH_UP, 0, 0, ms, tx, ty };
            script_frame(&in, 1);
        } else if (sscanf(line, "swipe %d %d %d %d %d", &tx, &ty, &tx1, &ty1, &tms) == 5) {
            int frames = tms * 1000 / (int)FRAME_US;
            frames = frames < 1 ? 1 : frames;
            for (int k = 0; k <= frames + 1; ++k) {
                int at = k > frames ? frames : k;
                input_t in = { !k ? IN_TOUCH_DOWN : k > frames ? IN_TOUCH_UP : IN_TOUCH_MOVE, 0, 0, (unsigned)(fake_us / 1000u),
                               tx + (tx1 - tx) * at / frames, ty + (ty1 - ty) * at / frames };
                script_frame(&in, 1);
            }
        } else if (sscanf(line, "run %319s", arg) == 1) {
            for (uint64_t until = fake_us + (uint64_t)atoi(arg) * 1000u; fake_us < until;) script_frame(0, 0);
        } else if (!strncmp(line, "rest", 4)) {
            for (int k = 0; k < 900 && (ui_moving() || ui_wake_pending()); ++k) script_frame(0, 0);
        } else if (sscanf(line, "plays %319s", arg) == 1) {
            now_file = strdup(arg); /* what plays is now this file's: as demo writing a new one */
            now_read();
        } else if (!strncmp(line, "api", 3) && (line[3] == '\n' || !line[3])) {
            api_wait(2000); /* every answer from Vamp OS's services in, a script's clock stopped meanwhile */
            lyrics_wait(2000);
            search_wait(2000);
            lib_ask_wait(2000);
            q2spot_wait(2000); /* a card app's (ui/q2spot.c) */
        } else if (sscanf(line, "library %319s", arg) == 1) {
            unsigned want = (unsigned)atoi(arg);
            for (uint64_t end = mono_us() + 5000000u; lib_generation() < want && mono_us() < end;) api_lib_wait(5);
            if (trace) fprintf(trace, "t=%llu lib gen=%u songs=%d\n", (unsigned long long)fake_us, lib_generation(), lib_songs());
            script_frame(0, 0); /* the swap's frame */
        } else if (sscanf(line, "sleep %319s", arg) == 1) {
            usleep((useconds_t)atoi(arg) * 1000u); /* real time passes, the clock stopped: a peer's own time to act */
        } else if (!strncmp(line, "stats reset", 11)) {
            ui_stats_reset();
        } else if (sscanf(line, "told %319s", arg) == 1) {
            FILE *o = fopen(arg, "w"); /* the status row's states as it reads them */
            if (o) fputs(status_told_text(), o), fclose(o);
        } else if (sscanf(line, "networks %319s", arg) == 1) {
            wifi_networks_file = strdup(arg); /* demo's networks are now this file's: as demo writing them anew */
            wifi_networks_changed();
        } else if (sscanf(line, "btdevices %319s", arg) == 1) {
            bt_devices_file = strdup(arg); /* the same for its Bluetooth devices */
            bt_devices_changed();
        } else if (sscanf(line, "carfile %319s", arg) == 1) {
            car_file = strdup(arg); /* Car Remote's pages see it at their next look (page_carremote.c car_poll) */
        } else if (!strncmp(line, "notice ", 7)) {
            notice_line(line + 7);
        } else if (sscanf(line, "shot %319s", arg) == 1) {
            ppm(arg);
        } else if (sscanf(line, "rows %319s", arg) == 1) {
            list_rows_dump(arg);
        } else if (sscanf(line, "layout %319s", arg) == 1) {
            list_layout_dump(arg);
        } else if (sscanf(line, "captions %319s", arg) == 1) {
            list_captions_dump(arg);
        } else if (sscanf(line, "subs %319s", arg) == 1) {
            list_subs_dump(arg);
        } else if (sscanf(line, "record %255s", arg) == 1) {
            if (!strcmp(arg, "off"))
                *record_dir = 0;
            else
                strcpy(record_dir, arg);
        }
        if (!ui_depth() || ui_quitting(0)) break;
    }
    fclose(f);
    if (trace) fclose(trace);
    write_stats();
    int code = 0;
    ui_quitting(&code);
    return code; /* a page that ended the program ends the script, with its code */
}

/* The program run again in place of this one, with the arguments this one was started with: its
 * path is run anew (so a newer q2ui put there is what runs) and so is
 * /mnt/data/q2ui.args. Where the pages were is saved first, and what this one had open is closed,
 * so the new one starts as from a shell, but for the settings pipe (--ctl), which is in the arguments
 * again and has no other way back. */
static char **started_with;
static void restart(void) {
    state_save();
    for (int fd = 3; fd < 64; ++fd)
        if (fd != player_ctl) close(fd);
    /* the path, not the file this process was started from: a newer q2ui mounted or moved there
     * since is the point (/proc/self/exe is still the old one). That file only when the path
     * cannot be run, or was a bare name found on PATH. */
    if (strchr(started_with[0], '/')) execv(started_with[0], started_with);
    execv("/proc/self/exe", started_with);
}

int main(int argc, char **argv) {
    char regular[256], medium[256], fallback[256];
    /* SIGHUP held from the first instruction: one that comes while the fonts, the library, the panel and input open
     * (Vamp OS's q2libd sends `sv hup` after its first library write) waits, and the loop's wait lets it in once its
     * handler is set (ui.c ui_run), where it starts q2ui again in place. Let in now, its default action ends q2ui.
     * SIGUSR2 (the stats start again, ui.c) is held the same way. */
    sigset_t hup;
    sigemptyset(&hup), sigaddset(&hup, SIGHUP), sigaddset(&hup, SIGUSR2);
    sigprocmask(SIG_BLOCK, &hup, 0);
    started_with = argv, ui_restart = restart;
    uint64_t t0 = mono_us();
    parse_file("/mnt/data/q2ui.args");
    parse(argc - 1, argv + 1);
    /* the stats file a q2ui once kept on the internal flash, and its half-written .new, not left there for good
     * (unless --stats chose that place) */
    if (strcmp(opt.stats, "/mnt/data/q2ui-stats.json"))
        unlink("/mnt/data/q2ui-stats.json"), unlink("/mnt/data/q2ui-stats.json.new");
    snprintf(regular, sizeof regular, "%s/inter.ttf", opt.fonts);
    snprintf(medium, sizeof medium, "%s/inter-medium.ttf", opt.fonts);
    snprintf(fallback, sizeof fallback, "%s/default.ttf", opt.fonts);
    if (text_open(regular, medium, fallback))
        return fprintf(stderr, "q2ui: no font in %s\n", opt.fonts), 2;
    if (lib_open(opt.db, *opt.catalogue ? opt.catalogue : 0, opt.limit))
        return fprintf(stderr, "q2ui: cannot read %s\n", opt.db), 2;
    if (fb_open(opt.fb, opt.bits)) return fprintf(stderr, "q2ui: cannot use %s\n", opt.fb), 2;
    panel_24bit();
    open_ms = (unsigned)((mono_us() - t0) / 1000u);
    /* the clock set before the services answer: a question one asks at once (a guest's, ui/guest.c) is timed from now */
    if (opt.script || opt.bench)
        ui_clock_fake(fake_us);
    else
        ui_clock_read();
    api_open(); /* before what plays is read: on Vamp OS it is Q2PLAY/1's */
    now_open();
    config_open();
    art_sync = opt.script || opt.bench; /* covers read in place: a script's pictures and a bench's times repeat */
    ui_on_hold(KEY_UI_RETURN, control_center);
    ui_on_pull(control_pull);
    if (opt.script) {
        int code = script(opt.script);
        fb_close();
        return code;
    }
    if (opt.bench) {
        ui_clock_fake(fake_us);
        first_page();
        ui_frame(0, 0);
        ui_mark_all(), ui_clock_fake(fake_us += FRAME_US), ui_frame(0, 0); /* both pages hold the page now */
        bench();
        write_stats();
        fb_close();
        return 0;
    }
    input_open(opt.input);
    input_flush(); /* nothing pressed before it had the screen is its to act on (a FIFO standing in for a device keeps such) */
    ui_clock_read(); /* the pages open at the time it is (a list's living row runs from its opening, ui/list.c live) */
    first_page();
    state_restore();
    then_open();
    ui_frame(0, 0);
    first_ms = (unsigned)((mono_us() - t0) / 1000u);
    text_readahead(); /* the fallback face into the page cache, off this thread, now the first frame is up */
    notice_open();
    notice_wake = wake_screen;
    notice_changed = write_stats; /* the card's state is seen in the stats file while the loop is not at rest */
    lock_changed = write_stats;   /* and Buttons Lock's card's */
    ui_on_rest(at_rest);
    ui_on_second(write_stats); /* and while it moves: the stats file is live, not only at rest */
    ui_on_stack(state_save); /* a page that never rests (Now Playing while a song plays) is still come back to */
    int code = ui_run();
    notice_close();
    write_stats();
    fb_close();
    return code;
}
