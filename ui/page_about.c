/* Now Playing More's About on Vamp OS: the playing song's details as today's OLED About paints them
 * (docs/oled-design.md#track-details, patch/np_about.c), from Q2LIB/1's `song ID` and `about ID` (docs/platform/
 * library.md), both asked as the page opens, each on its own connection (ui/libask.c). Nothing is drawn but the
 * header until an answer comes; a song the library has not got leaves its cells out.
 * - Header from y 46: the cover, 56 px with 6 px corners at x 24 (a #2C2C2E placeholder without one); beside it from
 *   x 92 the title in Inter Medium 20, the artist in Regular 15 Text Secondary and the length in Regular 13 Text
 *   Tertiary, centred on y 56, 77 and 95, each ellipsized.
 * - Quality line at y 112: a badge (20 px high, 6 px corners, a 1 px Text Secondary outline, the waveform glyph
 *   centred 11 px in, its label in Inter Medium 13 from 21 px in, 30 px wider than the label), then 10 px on the spec
 *   in Regular 13 Text Tertiary. Lossless for FLAC, ALAC, WAV, AIFF, APE and WavPack up to 16-bit and 48 kHz, Hi-Res
 *   Lossless above either ("FLAC · 16-bit / 44.1 kHz"); DSD for DSF and DFF, the spec its rate as a multiple of
 *   44.1 kHz from the bit rate ("DSD64"); a lossy file no badge and its spec alone ("MP3 · 320 kbps"). Q2LIB/1's
 *   format is the extension as it is, written in capitals as stock's Format reads.
 * - Grid from y 138, 44 px a row, two cells a row at x 24 and 192: the name in Regular 13 Text Tertiary centred 8 px
 *   down, the value in Regular 17 Text Primary 26 px down, ellipsized at 150 px. Album, Year, Genre, Bit Rate
 *   ("1,001 kbps"), Size ("38.3 MB": MB of 1,048,576 bytes, one decimal), then Location across the row: "SD Card ·
 *   FOLDER" for a card file (the song's folder under the card), "Server · Downloaded" for a server song with an
 *   offline copy (Q2LIB/1's copy=) or a file in an app's kept copies, "Server · Streaming" for one without, or a file
 *   straight in an app's stream/ folder. A cell whose value is unknown (empty, 0) is left out and the rest close up.
 * Taller than the screen, the wheel scrolls it a row at a time. Return goes back to Now Playing (More's pick closed
 * the sheet). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "q2ui.h"

#define HEAD_Y 46
#define ART 56
#define ART_R 6
#define ART_X 24
#define TEXT_X 92
#define TITLE_Y 56
#define ARTIST_Y 77
#define LEN_Y 95
#define QUALITY_Y 112
#define BADGE_H 20
#define BADGE_R 6
#define GLYPH_DX 11
#define BADGE_TEXT 21
#define BADGE_PAD 30
#define SPEC_GAP 10
#define GRID_Y 138
#define ROW 44
#define COL2 192
#define NAME_DY 8
#define VALUE_DY 26
#define VALUE_W 150
#define RIGHT (SCREEN_W - 24)
#define VIEW_Y 36 /* under the status row: a scrolled page is cut there */
#define DOT " \xc2\xb7 "
#define CELLS 6

enum { BADGE_NONE, BADGE_LOSSLESS, BADGE_HIRES, BADGE_DSD };
static const char *const badges[] = { "", "Lossless", "Hi-Res Lossless", "DSD" };

/* One About at a time: its answers land here, an answer for an earlier page (gen) dropped */
static struct {
    unsigned gen;
    int id, song, about; /* the song asked; 1 once each answer came */
    char title[160], artist[160], album[160], genre[96], len[16], spec[64];
    int year, badge, n, wide, off;
    struct {
        const char *name;
        char value[200];
    } cell[CELLS];
    char path[300], copy[300], format[16];
    int bits, rate, kbps, secs;
    long long size;
} ab;

static void clock_of(int s, char *out, size_t room) {
    if (s >= 3600) snprintf(out, room, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, room, "%d:%02d", s / 60, s % 60);
}
/* "1978 kbps" as "1,978 kbps" (np_about.c ab_thousands) */
static void thousands(int v, char *out, size_t room) {
    char d[16];
    size_t o = 0;
    int n = snprintf(d, sizeof d, "%d", v);
    for (int i = 0; i < n && o + 2 < room; ++i) {
        if (i && (n - i) % 3 == 0) out[o++] = ',';
        out[o++] = d[i];
    }
    snprintf(out + o, room - o, " kbps");
}
static int one_of(const char *s, const char *const *list) {
    for (; *list; ++list)
        if (!strcasecmp(s, *list)) return 1;
    return 0;
}
/* 44100 as "44.1 kHz", 48000 as "48 kHz" */
static void khz(int hz, char *out, size_t room) {
    if (hz % 1000 / 100) snprintf(out, room, "%d.%d kHz", hz / 1000, hz % 1000 / 100);
    else snprintf(out, room, "%d kHz", hz / 1000);
}
/* the quality line (np_about.c ab_quality), from about's format, bits, rate and kbps */
static void quality(void) {
    static const char *const lossless[] = { "FLAC", "ALAC", "WAV", "AIFF", "AIF", "APE", "WV", "WAVPACK", 0 },
                             *const dsd[] = { "DSF", "DFF", "DSD", 0 };
    char codec[16], bits[16] = "", rate[16] = "";
    size_t i = 0;
    for (; ab.format[i] && i < sizeof codec - 1; ++i) codec[i] = ab.format[i] >= 'a' && ab.format[i] <= 'z' ? ab.format[i] - 32 : ab.format[i];
    codec[i] = 0;
    ab.badge = BADGE_NONE, *ab.spec = 0;
    if (!*codec) return;
    if (ab.bits > 0) snprintf(bits, sizeof bits, "%d-bit", ab.bits);
    if (ab.rate > 0) khz(ab.rate, rate, sizeof rate);
    if (one_of(codec, dsd)) {
        static const int mult[] = { 64, 128, 256, 512 };
        int m = 0, x = ab.kbps > 0 ? (ab.kbps * 10 + 441) / 882 : 0; /* kbps / (2 x 44.1) */
        for (int k = 1; k < 4; ++k)
            if (abs(x - mult[k]) < abs(x - mult[m])) m = k;
        ab.badge = BADGE_DSD;
        if (x) snprintf(ab.spec, sizeof ab.spec, "DSD%d", mult[m]);
        else snprintf(ab.spec, sizeof ab.spec, "%s", codec);
    } else if (one_of(codec, lossless)) {
        ab.badge = ab.bits > 16 || ab.rate > 48000 ? BADGE_HIRES : BADGE_LOSSLESS;
        snprintf(ab.spec, sizeof ab.spec, "%s%s%s%s%s", codec, *bits || *rate ? DOT : "", bits, *bits && *rate ? " / " : "",
                 rate);
    } else if (ab.kbps > 0)
        snprintf(ab.spec, sizeof ab.spec, "%s" DOT "%d kbps", codec, ab.kbps);
    else
        snprintf(ab.spec, sizeof ab.spec, "%s", codec);
}
/* Location in plain words (np_about.c ab_location): a server song by its offline copy; a card file by its path */
static int location(char *out, size_t room) {
    if (ab.id >= LIB_SERVER_ID) {
        snprintf(out, room, "Server" DOT "%s", *ab.copy ? "Downloaded" : "Streaming");
        return 1;
    }
    if (strncmp(ab.path, "/mnt/mmc/", 9)) return 0;
    const char *rel = ab.path + 9, *slash = strrchr(rel, '/');
    if (*rel == '.') { /* a card app's hidden folder: a file straight in its stream/ is a stream, any other a kept copy */
        const char *in = strchr(rel, '/');
        int stream = in && !strncmp(in, "/stream/", 8) && !strchr(in + 8, '/');
        snprintf(out, room, "Server" DOT "%s", stream ? "Streaming" : "Downloaded");
    } else if (!strncmp(rel, "Subsonic/", 9))
        snprintf(out, room, "Server" DOT "Downloaded");
    else if (slash)
        snprintf(out, room, "SD Card" DOT "%.*s", (int)(slash - rel), rel);
    else
        snprintf(out, room, "SD Card");
    return 1;
}
/* the header's, the quality line's and the cells' words from the answers so far */
static void lay(void) {
    static const char *const names[CELLS] = { "Album", "Year", "Genre", "Bit Rate", "Size", "Location" };
    const ui_now *n = now_get();
    int secs = ab.secs > 0 ? ab.secs : n->id == ab.id ? n->len_s : 0;
    if (secs > 0) clock_of(secs, ab.len, sizeof ab.len);
    quality();
    ab.n = ab.wide = 0;
    for (int i = 0; i < CELLS; ++i) {
        char *v = ab.cell[ab.n].value;
        size_t room = sizeof ab.cell[0].value;
        int known = 0;
        if (i == 0) known = snprintf(v, room, "%s", ab.album) > 0;
        else if (i == 1) known = ab.year > 0 && snprintf(v, room, "%d", ab.year) > 0;
        else if (i == 2) known = snprintf(v, room, "%s", ab.genre) > 0;
        else if (i == 3) known = ab.kbps > 0, thousands(ab.kbps, v, room);
        else if (i == 4) known = ab.size > 0 && snprintf(v, room, "%.1f MB", (double)ab.size / 1048576.0) > 0;
        else known = ab.about && location(v, room);
        if (!known) continue;
        ab.cell[ab.n++].name = names[i];
        ab.wide = i == CELLS - 1;
    }
    ui_mark_all(), ui_again(); /* a frame for the answer, though nothing moves */
}
static int song_said(void *ctx, const char *l) {
    char v[16];
    if ((uintptr_t)ctx != ab.gen) return 1; /* an earlier page's */
    if (l && !strncmp(l, "song ", 5)) {
        api_field(l, "title", ab.title, sizeof ab.title);
        api_field(l, "artist", ab.artist, sizeof ab.artist);
        api_field(l, "album", ab.album, sizeof ab.album);
        api_field(l, "genre", ab.genre, sizeof ab.genre);
        ab.year = api_field(l, "year", v, sizeof v) ? atoi(v) : 0;
        ab.secs = api_field(l, "time", v, sizeof v) ? atoi(v) : 0;
        ab.song = 1;
        lay();
    }
    return 1;
}
static int about_said(void *ctx, const char *l) {
    char v[32];
    if ((uintptr_t)ctx != ab.gen) return 1;
    if (l && !strncmp(l, "about ", 6)) {
        api_field(l, "path", ab.path, sizeof ab.path);
        api_field(l, "copy", ab.copy, sizeof ab.copy);
        api_field(l, "format", ab.format, sizeof ab.format);
        ab.bits = api_field(l, "bits", v, sizeof v) ? atoi(v) : 0;
        ab.rate = api_field(l, "rate", v, sizeof v) ? atoi(v) : 0;
        ab.kbps = api_field(l, "kbps", v, sizeof v) ? atoi(v) : 0;
        ab.size = api_field(l, "size", v, sizeof v) ? atoll(v) : 0;
        ab.about = 1;
        lay();
    }
    return 1;
}

static void *a_open(void *arg) {
    (void)arg;
    const ui_now *n = now_get();
    char cmd[32];
    unsigned gen = ab.gen + 1;
    memset(&ab, 0, sizeof ab);
    ab.gen = gen, ab.id = n->id;
    snprintf(ab.title, sizeof ab.title, "%s", n->title); /* now's words until song's come */
    snprintf(ab.artist, sizeof ab.artist, "%s", n->artist);
    lay();
    icon(ui_light ? "quality_l." : "quality_d."); /* loaded now: a draw reads no file */
    snprintf(cmd, sizeof cmd, "song %d", ab.id);
    lib_ask(cmd, song_said, (void *)(uintptr_t)gen);
    snprintf(cmd, sizeof cmd, "about %d", ab.id);
    lib_ask(cmd, about_said, (void *)(uintptr_t)gen);
    return &ab;
}
static void a_close(void *st) {
    (void)st;
    ++ab.gen; /* answers still on their way go nowhere */
}
static int grid_end(void) { return GRID_Y + ((ab.n - ab.wide + 1) / 2 + ab.wide) * ROW; }
static void a_event(void *st, const input_t *e) {
    (void)st;
    if (e->type == IN_KEY_UP && e->value == KEY_UI_RETURN) {
        ui_pop();
        return;
    }
    if (e->type == IN_TICK) {
        int room = grid_end() - SCREEN_H, to = ab.off + e->value * ROW;
        to = to > room ? room : to;
        to = to < 0 ? 0 : to;
        if (to != ab.off) ab.off = to, ui_mark_all();
    }
}
static void text_at(int face, int px, const char *s, float x, float cy, float w, uint32_t rgb) {
    run_t run;
    if (!s || !*s) return;
    run_make(&run, face, TYPE(px), s, (int)w);
    run_draw(&run, x, cy - TYPE(px) / 2.0f, rgb, 256);
}
static void a_draw(void *st, rect_t r) {
    (void)st;
    fill(r, tok(TOK_CANVAS));
    rect_t was = clip_get(), view;
    if (!rect_meet(r, (rect_t){ 0, ab.off ? VIEW_Y : 0, SCREEN_W, SCREEN_H }, &view)) return;
    clip_set(view);
    float y = HEAD_Y - ab.off;
    const image_t *art = now_get()->id == ab.id ? now_cover() : 0;
    if (art) image_draw(art, (rectf_t){ ART_X, y, ART, ART }, ART_R, 0, 256, -1);
    else fill_round((rectf_t){ ART_X, y, ART, ART }, ART_R, 0, ui_light ? 0xe5e5ea : 0x2c2c2e, 1, 0);
    text_at(FACE_MEDIUM, 20, ab.title, TEXT_X, TITLE_Y - ab.off, RIGHT - TEXT_X, tok(TOK_PRIMARY));
    text_at(FACE_REGULAR, 15, ab.artist, TEXT_X, ARTIST_Y - ab.off, RIGHT - TEXT_X, tok(TOK_SECONDARY));
    text_at(FACE_REGULAR, 13, ab.len, TEXT_X, LEN_Y - ab.off, RIGHT - TEXT_X, tok(TOK_TERTIARY));
    float qy = QUALITY_Y - ab.off, sx = ART_X;
    if (ab.badge) {
        run_t label;
        run_make(&label, FACE_MEDIUM, TYPE(13), badges[ab.badge], 200);
        float bw = label.w + BADGE_PAD;
        fill_round((rectf_t){ ART_X, qy, bw, BADGE_H }, BADGE_R, 0, tok(TOK_SECONDARY), 1, 0); /* the outline */
        fill_round((rectf_t){ ART_X + 1, qy + 1, bw - 2, BADGE_H - 2 }, BADGE_R - 1, 0, tok(TOK_CANVAS), 1, 0);
        const image_t *g = icon(ui_light ? "quality_l." : "quality_d.");
        if (g)
            image_draw(g, (rectf_t){ ART_X + GLYPH_DX - g->w / 2.0f, qy + (BADGE_H - g->h) / 2.0f, (float)g->w, (float)g->h },
                       0, 0, 256, -1);
        run_draw(&label, ART_X + BADGE_TEXT, qy + (BADGE_H - TYPE(13)) / 2.0f, tok(TOK_PRIMARY), 256);
        sx += bw + SPEC_GAP;
    }
    text_at(FACE_REGULAR, 13, ab.spec, sx, qy + BADGE_H / 2.0f, RIGHT - sx, tok(TOK_TERTIARY));
    for (int i = 0, slot = 0; i < ab.n; ++i, ++slot) {
        int wide = ab.wide && i == ab.n - 1;
        if (wide && slot & 1) ++slot; /* Location starts a row of its own */
        float cx = slot & 1 ? COL2 : ART_X, cy = GRID_Y + slot / 2 * ROW - ab.off;
        text_at(FACE_REGULAR, 13, ab.cell[i].name, cx, cy + NAME_DY, VALUE_W, tok(TOK_TERTIARY));
        text_at(FACE_REGULAR, 17, ab.cell[i].value, cx, cy + VALUE_DY, wide ? RIGHT - cx : VALUE_W, tok(TOK_PRIMARY));
    }
    clip_set(was);
}
static int a_where(void *st, char *name, size_t room) {
    (void)st;
    snprintf(name, room, "npabout");
    return -1;
}
/* a script's trace line: the quality line and each cell as NAME:VALUE, percent-encoded, and the scroll */
static int a_trace(void *st, char *out, size_t room) {
    (void)st;
    char cells[1400] = "", one[260], enc[800], spec[200], head[700];
    size_t o = 0;
    for (int i = 0; i < ab.n && o < sizeof cells - 1; ++i) {
        snprintf(one, sizeof one, "%s%s:%s", i ? "|" : "", ab.cell[i].name, ab.cell[i].value);
        o += (size_t)snprintf(cells + o, sizeof cells - o, "%s", one);
    }
    api_pct(cells, enc, sizeof enc);
    api_pct(ab.spec, spec, sizeof spec);
    snprintf(one, sizeof one, "%s|%s|%s", ab.title, ab.artist, ab.len);
    api_pct(one, head, sizeof head);
    char badge[40];
    api_pct(badges[ab.badge][0] ? badges[ab.badge] : "-", badge, sizeof badge);
    return snprintf(out, room, "sel=-1 about=%d head=%s badge=%s spec=%s cells=%s off=%d", ab.about, head, badge, spec, enc,
                    ab.off);
}
const ui_page page_about = { "npabout", a_open, a_event, 0, a_draw, a_close, 0, a_where, 0, a_trace };
