/* q2tuner: VampOS's radio (docs/tuner.md), Q2RADIO/1 on /run/vamp/radio.sock (docs/platform/radio.md). Today's
 * Vamp's Radio, Home's row (docs/internals.md#radio-home), as a service: the FM stations that reach the Q2's place, from
 * q2radiofetch (patch/radiofetch.c), and the simulated FM receiver they are heard through (patch/fmrx.c and
 * patch/tuner_core.c, docs/internals.md#radio-static). q2ui draws the dial and tells this where the needle is.
 *
 * The receiver's sound goes to q2player through q2playd: the first `tune` takes Q2PLAY/1's audio focus with
 * `source pcm` and writes what the receiver hears into q2playd's PCM FIFO (/run/vamp/play.pcm) as an endless WAV,
 * 48 kHz 16-bit stereo, paced by the player reading it. A station's stream is decoded by `q2player --decode URL`
 * (player/decode.c: the player's own FFmpeg, its HTTPS and its cache), whose 48 kHz PCM is the receiver's programme
 * and whose `StreamTitle:` lines are the song's title. A `focus lost` from Q2PLAY/1 (the Library's Play, a stop from
 * anyone) ends the receiver, as `stop` does.
 *
 * The dial's place is kept where today's Vamp keeps it, so the owner finds the station they left in either system:
 * /mnt/mmc/Radio/.local/freq (the frequency in 10 kHz as decimal text, no line end) and .local/zip (five digits, no
 * line end; absent for the network's place). --root prefixes every path, and --fetch, --decoder and --second-ms
 * (the retry waits' second, in ms) are test/tuner.py's. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "fmrx.h"
#include "q2perm.h"
#include "tuner_core.h"

#define SOCK "/run/vamp/radio.sock"
#define PLAY_SOCK "/run/vamp/play.sock"
#define PLAY_PCM "/run/vamp/play.pcm" /* q2playd's FIFO for `source pcm` (docs/playd.md#a-pcm-source) */
#define NET_SOCK "/run/vamp/net.sock"
#define FREQ_FILE "/mnt/mmc/Radio/.local/freq" /* today's Vamp's (patch/radio_tuner.c FREQ_FILE) */
#define ZIP_FILE "/mnt/mmc/Radio/.local/zip"
#define LIST_FILE "/tmp/q2tuner.list" /* q2radiofetch --out: the list, whole or not at all */
#define FETCH_BIN "/usr/bin/q2radiofetch"
#define DECODER_BIN "/usr/bin/q2player"
#define CLIENTS 8
#define LINE_MAX_ 512
#define MAX_ST 64     /* FM stations a list holds, as today */
#define URL_LEN 512
#define LO 8790       /* the band's ends, in 10 kHz, the unit of every frequency here */
#define HI 10790
#define ON 4          /* a station within 0.04 MHz of the needle is the one it is on */
#define DEFAULT_FREQ 9310 /* today's first place, before any is saved */
#define LAND_MS 350   /* the needle at rest this long before a stream starts and the place is saved (today's) */
#define WARM_MS 4000  /* a stream left loaded this long after the needle leaves its station (today's) */
#define RATE 48000
#define RING (2 * RATE) /* frames of programme held: two seconds, as q2video's */
#define PIPE_BYTES 16384 /* the FIFO's size: what the receiver runs ahead of the player by, 85 ms */

static char root[256];
static const char *fetch_bin = FETCH_BIN, *decoder_bin = DECODER_BIN;
static int second_ms = 1000;

static char *path(const char *rel) { /* rel under --root, in one of four buffers (no expression needs more) */
    static char b[4][512];
    static int k;
    k = (k + 1) % 4;
    snprintf(b[k], sizeof b[k], "%s%s", root, rel);
    return b[k];
}

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* A line in the service's log (runit's, the unified log's). The services append to one log
 * (/run/vamp/services.log), where each write(2) lands whole, so the line is made whole first, name and newline
 * included, and written in one: a line written in pieces can have another service's line land inside it. A message
 * longer than the buffer is cut, its newline kept. */
static void say(const char *fmt, ...) {
    static const char name[] = "q2tuner: ";
    char b[4096];
    memcpy(b, name, sizeof name - 1);
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(b + sizeof name - 1, sizeof b - sizeof name, fmt, a);
    va_end(a);
    size_t len = sizeof name - 1 + (n < 0 ? 0 : n < (int)(sizeof b - sizeof name) ? (size_t)n : sizeof b - sizeof name - 1);
    b[len++] = '\n';
    (void)!write(2, b, len);
}

/* ---- the free text of a field, percent-encoded as docs/platform/README.md#the-common-shape says ---- */

static const char *enc(const char *s) {
    static char b[4][1024];
    static int k;
    k = (k + 1) % 4;
    char *o = b[k];
    size_t j = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && j + 4 < sizeof b[k]; ++p)
        if (*p < 0x21 || *p == '%' || *p == '"' || *p == '=' || *p == 0x7f) j += (size_t)sprintf(o + j, "%%%02X", *p);
        else o[j++] = (char)*p;
    o[j] = 0;
    return o;
}

/* ---- the song title as the tuner shows it (patch/radio_tuner.c tuner_title, cased and icy_pairs, ported) ---- */

/* All capitals made title case, words with a dot, slash, apostrophe or digit left as they are, the small words lower
 * case after the first; any lower case letter and the station's own casing is kept. */
static void cased(char *s) {
    static const char *const small[] = {"a", "an", "and", "as", "at", "by", "for", "in", "of", "on", "or", "the", "to", "vs", "with"};
    int lower = 0;
    for (char *c = s; *c; ++c) lower |= *c >= 'a' && *c <= 'z';
    if (lower) return;
    for (char *w = s, first = 1; *w;) {
        char *e = w;
        int keep = 0;
        while (*e && *e != ' ') keep |= *e == '.' || *e == '/' || *e == '\'' || (*e >= '0' && *e <= '9'), ++e;
        if (!keep) {
            for (char *c = w + 1; c < e; ++c)
                if (*c >= 'A' && *c <= 'Z' && c[-1] != '-') *c += 32;
            for (unsigned k = 0; !first && k < sizeof small / sizeof *small; ++k)
                if ((size_t)(e - w) == strlen(small[k]) && !strncasecmp(w, small[k], (size_t)(e - w))) *w += 32 * (*w <= 'Z');
        }
        first = 0;
        w = *e ? e + 1 : e;
    }
}

/* iHeart's key="value" pairs into artist, song and a spot's text= (128 bytes each); 0 when it has none */
static int icy_pairs(const char *in, char *artist, char *song, char *spot) {
    int pairs = 0;
    artist[0] = song[0] = spot[0] = 0;
    for (const char *p = in; (p = strstr(p, "=\""));) {
        const char *k = p;
        while (k > in && ((k[-1] | 32) >= 'a' && (k[-1] | 32) <= 'z')) --k;
        const char *v = p + 2, *e = strchr(v, '"');
        if (!e) break;
        char *to = !strncmp(k, "artist=", 7) ? artist : !strncmp(k, "title=", 6) ? song : !strncmp(k, "text=", 5) ? spot : 0;
        if (to) snprintf(to, 128, "%.*s", (int)(e - v), v), cased(to);
        pairs = 1, p = e + 1;
    }
    return pairs;
}

static void tuner_title(const char *in, char *out, size_t cap) {
    char artist[128], song[128], spot[128];
    if (!icy_pairs(in, artist, song, spot)) snprintf(out, cap, "%s", in), cased(out);
    else if (artist[0] && song[0]) snprintf(out, cap, "%s - %s", artist, song);
    else snprintf(out, cap, "%s", song[0] ? song : artist[0] ? artist : spot);
}

/* ---- the station list ---- */

typedef struct {
    int freq, db;
    float km;
    char call[8], name[48], city[40], url[URL_LEN];
} station;

static station st[MAX_ST];
static int n_st = -1; /* -1 before the first list */
static char near[40];

/* "93.1" as 931, "12.5" as 125: one decimal kept */
static int tenths(const char *s) {
    int v = 0, frac = -1;
    for (; (*s >= '0' && *s <= '9') || *s == '.'; ++s)
        if (*s == '.') frac = 0;
        else if (frac < 1) v = v * 10 + *s - '0', frac += frac >= 0;
    return frac < 0 ? v * 10 : v;
}

/* LIST_FILE's FM rows (patch/radiofetch_core.c rf_text: call, band, MHz, km, dB, name, city, then source=url fields;
 * the first stream kept), at most MAX_ST in the band. -1 with no file; else the count, 0 for a list with no FM row. */
static int list_read(void) {
    FILE *f = fopen(path(LIST_FILE), "r");
    if (!f) return -1;
    static char line[4096];
    int n = 0;
    float best = 1e9f;
    static station got[MAX_ST];
    char where[40] = "";
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *fld[8] = {0};
        int k = 0;
        for (char *p = line; k < 8; ++k) {
            fld[k] = p;
            p = strchr(p, '\t');
            if (!p) {
                ++k;
                break;
            }
            *p++ = 0;
        }
        if (line[0] == '#' || k < 7 || strcmp(fld[1], "FM") || n == MAX_ST) continue;
        int freq = tenths(fld[2]) * 10;
        if (freq < LO || freq > HI) continue;
        station *s = &got[n];
        memset(s, 0, sizeof *s);
        s->freq = freq, s->km = tenths(fld[3]) / 10.0f, s->db = atoi(fld[4]);
        snprintf(s->call, sizeof s->call, "%s", fld[0]);
        snprintf(s->name, sizeof s->name, "%s", fld[5][0] ? fld[5] : fld[0]);
        snprintf(s->city, sizeof s->city, "%s", fld[6]);
        if (k >= 8 && fld[7]) {
            char *eq = strchr(fld[7], '='), *tab = eq ? strchr(eq, '\t') : 0;
            if (tab) *tab = 0;
            if (eq) snprintf(s->url, sizeof s->url, "%s", eq + 1);
        }
        if (s->km < best) best = s->km, snprintf(where, sizeof where, "%s", s->city);
        ++n;
    }
    fclose(f);
    for (int i = 1; i < n; ++i) /* in frequency order */
        for (int j = i; j > 0 && got[j].freq < got[j - 1].freq; --j) {
            station t = got[j];
            got[j] = got[j - 1], got[j - 1] = t;
        }
    memcpy(st, got, (size_t)n * sizeof *st);
    n_st = n;
    snprintf(near, sizeof near, "%s", where);
    return n;
}

static int streams(int i) { return i >= 0 && st[i].url[0]; }

/* the station within ON of f, the nearest; -1 for none */
static int at(int f) {
    int best = -1, bd = ON + 1;
    for (int i = 0; i < n_st; ++i) {
        int d = abs(st[i].freq - f);
        if (d < bd) bd = d, best = i;
    }
    return best;
}

/* ---- the receiver: its state, shared with the writer thread under mu ---- */

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int on;      /* a receiver: the player taken, the writer writing */
    int paused;  /* pause: its gain 0, the player paused */
    int freq;    /* the needle */
    int feed;    /* the station whose stream is loaded, -1 none */
    int pid, out, err; /* the decoder and its two pipes */
    long long ended;   /* when the loaded stream's decoder ended, to start it again; 0 none waiting */
    int sounded;       /* the loaded stream has sounded since it was named */
    tuner_feed tf;     /* tuner_core.c's: primed, stalled, tries */
    short ring[2 * RING];
    unsigned head, tail;
    int part; /* bytes of a frame the last read of the decoder left over */
    fmrx_params p;
    char title[256];    /* the loaded stream's song, as shown */
    char err_part[256]; /* the decoder's line so far */
    int elen;
    int pcm;      /* q2playd's FIFO, for writing */
    int play;     /* the Q2PLAY/1 connection */
    char pbuf[LINE_MAX_];
    int plen;
    int noplay;   /* the player could not be taken: state error until the next tune */
} rx = {.feed = -1, .pid = 0, .out = -1, .err = -1, .pcm = -1, .play = -1};
static fmrx radio; /* the writer's */
static volatile int quitting;

/* The multipath depth for a station km away: next to none within 5 km, most of it at 45 (today's flutter). */
static float flutter(float km) {
    float x = (km - 5) / 40;
    return 0.03f + 0.8f * (x < 0 ? 0 : x > 1 ? 1 : x);
}

/* The receiver's carrier, as patch/radio_tuner.c receive: a station with no stream is an unmodulated carrier at the
 * edge of reception (9 dB, flutter 0.7); else the loaded stream's station however far the needle is from it (the IF
 * filter silences a far one); else no carrier, the empty channel's hiss. mu held. */
static void receive(void) {
    int here = at(rx.freq), c = -1;
    fmrx_params p = {FMRX_NO_CARRIER, 0, 0, rx.paused ? 0.0f : 1.0f, 0};
    if (here >= 0 && !streams(here)) c = here, p.level = 9, p.fade = 0.7f, p.station = -st[here].freq;
    else if (rx.feed >= 0) c = rx.feed, p.level = (float)st[c].db, p.fade = flutter(st[c].km), p.station = st[c].freq;
    if (c >= 0) p.offset = (float)((rx.freq - st[c].freq) * 10);
    rx.p = p;
}

/* The stream the receiver should load at the needle (patch/radio_tuner.c source): the station it is on, or on an
 * empty channel the stronger neighbour 0.2 MHz either side (on the 0.1 MHz grid) at 70 dB or more, which splatters
 * in, the one loaded kept on a tie; -1 for none. */
static int source(void) {
    int here = at(rx.freq);
    if (here >= 0) return streams(here) ? here : -1;
    int a = at((rx.freq - 20 + 5) / 10 * 10), b = at((rx.freq + 20 + 5) / 10 * 10), best = -1;
    if (streams(a) && st[a].db >= 70) best = a;
    if (streams(b) && st[b].db >= 70 && (best < 0 || st[b].db > st[best].db || b == rx.feed)) best = b;
    if (best >= 0 && a == rx.feed && streams(a) && st[a].db >= 70) best = a;
    return best;
}

/* ---- the decoder: `q2player --decode URL`, its PCM on one pipe, its lines on another ---- */

static void decoder_halt(void) { /* mu held */
    if (rx.pid > 0) kill(rx.pid, SIGKILL), waitpid(rx.pid, 0, 0);
    if (rx.out >= 0) close(rx.out);
    if (rx.err >= 0) close(rx.err);
    rx.pid = 0, rx.out = rx.err = -1, rx.elen = 0, rx.part = 0;
    rx.tf.primed = rx.tf.stalled = 0;
    rx.tail = rx.head;
}

static void decoder_start(void) { /* mu held; rx.feed's stream */
    decoder_halt();
    int o[2], e[2];
    if (rx.feed < 0 || pipe2(o, O_CLOEXEC)) return;
    if (pipe2(e, O_CLOEXEC)) return close(o[0]), close(o[1]), (void)0;
    pid_t pid = fork();
    if (!pid) {
        dup2(o[1], 1), dup2(e[1], 2);
        execl(decoder_bin, decoder_bin, "--decode", st[rx.feed].url, (char *)0);
        _exit(127);
    }
    close(o[1]), close(e[1]);
    if (pid < 0) return close(o[0]), close(e[0]), (void)0;
    rx.pid = pid, rx.out = o[0], rx.err = e[0];
    fcntl(rx.out, F_SETFL, O_NONBLOCK), fcntl(rx.err, F_SETFL, O_NONBLOCK);
    rx.ended = 0;
    say("%s's stream started (pid %d, %d ends before)", st[rx.feed].call, pid, rx.tf.tries);
}

/* the loaded stream changed to s (-1 none): its title and count anew. mu held */
static void load(int s) {
    rx.feed = s, rx.title[0] = 0, rx.sounded = 0, rx.tf.tries = 0, rx.ended = 0;
    if (s >= 0) decoder_start();
    else decoder_halt();
    receive();
}

/* The decoder ended: started again after tuner_core.c's wait, 1, 2, 4, 8 s, then every 15 s. mu held */
static void decoder_ended(void) {
    say("%s's stream ended", rx.feed >= 0 ? st[rx.feed].call : "?");
    decoder_halt();
    tuner_ended(&rx.tf);
    rx.ended = now_ms() | 1;
}

/* a line of the decoder's: its stream's StreamTitle as the title */
static void decoder_line(const char *l) {
    while (*l == ' ') ++l;
    if (strncmp(l, "StreamTitle:", 12)) return;
    l += 12;
    while (*l == ' ') ++l;
    tuner_title(l, rx.title, sizeof rx.title);
}

/* The decoder's pipes, from the main loop: PCM into the ring while it has room, lines as they end. */
static void decoder_read(int pcm_ready, int err_ready) {
    pthread_mutex_lock(&mu);
    if (pcm_ready && rx.out >= 0) {
        static short buf[2 * 2048];
        unsigned room = RING - (rx.head - rx.tail);
        int want = (int)(room < 2048 ? room : 2048) * 4 - rx.part;
        ssize_t r = want > 0 ? read(rx.out, (char *)buf + rx.part, (size_t)want) : -1;
        if (r == 0 || (r < 0 && errno != EAGAIN && want > 0)) decoder_ended();
        else if (r > 0) {
            r += rx.part; /* a frame a read cut in two is kept at the buffer's front for the next */
            unsigned frames = (unsigned)r / 4;
            for (unsigned i = 0; i < frames; ++i) {
                unsigned a = (rx.head + i) % RING;
                rx.ring[2 * a] = buf[2 * i], rx.ring[2 * a + 1] = buf[2 * i + 1];
            }
            rx.head += frames;
            rx.part = (int)(r % 4);
            memmove(buf, (char *)buf + frames * 4, (size_t)rx.part);
        }
    }
    if (err_ready && rx.err >= 0) {
        char c[256];
        ssize_t r = read(rx.err, c, sizeof c);
        for (ssize_t i = 0; i < r; ++i)
            if (c[i] == '\n') rx.err_part[rx.elen] = 0, decoder_line(rx.err_part), rx.elen = 0;
            else if (rx.elen < (int)sizeof rx.err_part - 1) rx.err_part[rx.elen++] = c[i];
    }
    pthread_mutex_unlock(&mu);
}

/* ---- the writer: the receiver a block at a time, into the player's FIFO ---- */

static void *writer(void *unused) {
    (void)unused;
    static float in[2 * TUNER_FRAMES], out[2 * TUNER_FRAMES];
    static short pcm[2 * TUNER_FRAMES];
    while (!quitting) {
        pthread_mutex_lock(&mu);
        int fd = rx.pcm;
        if (!rx.on || fd < 0) {
            pthread_mutex_unlock(&mu);
            usleep(20000);
            continue;
        }
        int prog = tuner_take(&rx.tf, rx.head - rx.tail); /* dry: the carrier drops until primed again */
        for (unsigned i = 0; prog && i < TUNER_FRAMES; ++i) {
            unsigned a = (rx.tail + i) % RING;
            in[2 * i] = rx.ring[2 * a] / 32768.0f, in[2 * i + 1] = rx.ring[2 * a + 1] / 32768.0f;
        }
        if (prog) rx.tail += TUNER_FRAMES, rx.sounded = 1;
        fmrx_params p = rx.p;
        if (!prog && rx.feed >= 0 && p.station == st[rx.feed].freq) p.level = FMRX_NO_CARRIER; /* named, not sounding */
        pthread_mutex_unlock(&mu);
        if (!fmrx_run(&radio, &p, prog ? in : 0, out, TUNER_FRAMES)) memset(out, 0, sizeof out);
        for (int i = 0; i < 2 * TUNER_FRAMES; ++i) {
            float v = out[i] * 32767.0f;
            pcm[i] = (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        size_t done = 0;
        while (done < sizeof pcm && !quitting) { /* paced by the player; a stop closes fd only once this has let go */
            pthread_mutex_lock(&mu);
            int still = rx.on && rx.pcm == fd;
            pthread_mutex_unlock(&mu);
            if (!still) break;
            struct pollfd w = {fd, POLLOUT, 0};
            if (poll(&w, 1, 100) <= 0) continue;
            ssize_t r = write(fd, (char *)pcm + done, sizeof pcm - done);
            if (r > 0) done += (size_t)r;
            else if (r < 0 && errno != EAGAIN && errno != EINTR) break;
        }
    }
    return 0;
}

/* ---- Q2PLAY/1: the player taken and given back ---- */

static int play_line(int fd, char *out, size_t room, int ms) { /* one line, or -1 by ms */
    size_t n = 0;
    long long until = now_ms() + ms;
    while (n + 1 < room) {
        struct pollfd p = {fd, POLLIN, 0};
        int left = (int)(until - now_ms());
        if (left <= 0 || poll(&p, 1, left) <= 0) return -1;
        char c;
        if (read(fd, &c, 1) != 1) return -1;
        if (c == '\n') break;
        out[n++] = c;
    }
    out[n] = 0;
    return 0;
}

static void play_say(const char *s) {
    if (rx.play >= 0 && write(rx.play, s, strlen(s)) < 0) say("Q2PLAY/1: %s", strerror(errno));
}

/* The FIFO opened for writing (RDWR: the open never waits for the player, and the player sees an end only once this
 * closes it), its WAV header in, then `source pcm` on Q2PLAY/1. 0 with the player taken. mu held. */
static int player_take(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path(PLAY_SOCK));
    char l[LINE_MAX_];
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a)) {
        if (fd >= 0) close(fd);
        return say("%s: %s", PLAY_SOCK, strerror(errno)), -1;
    }
    int pcm = open(path(PLAY_PCM), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (pcm < 0) return say("%s: %s", PLAY_PCM, strerror(errno)), close(fd), -1;
    fcntl(pcm, F_SETPIPE_SZ, PIPE_BYTES);
    /* RIFF and data sizes 0xffffffff: FFmpeg's WAV reader takes them as "until the end" */
    static const unsigned char wav[44] = {'R', 'I', 'F', 'F', 0xff, 0xff, 0xff, 0xff, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                                          16, 0, 0, 0, 1, 0, 2, 0, 0x80, 0xbb, 0, 0, 0, 0xee, 2, 0, 4, 0, 16, 0,
                                          'd', 'a', 't', 'a', 0xff, 0xff, 0xff, 0xff};
    if (write(pcm, wav, sizeof wav) != sizeof wav) return close(pcm), close(fd), -1;
    rx.play = fd;
    play_say("Q2PLAY/1\nsource pcm title=Radio\n");
    if (play_line(fd, l, sizeof l, 2000) || strcmp(l, "Q2PLAY/1 ok") || play_line(fd, l, sizeof l, 2000) || strcmp(l, "ok")) {
        say("Q2PLAY/1 did not give the player: %s", l);
        close(pcm), close(fd), rx.play = -1;
        return -1;
    }
    rx.pcm = pcm, rx.plen = 0;
    return 0;
}

static void player_drop(int release) { /* mu held */
    if (rx.play >= 0 && release) play_say("focus release\n");
    if (rx.play >= 0) close(rx.play);
    int pcm = rx.pcm;
    rx.play = rx.pcm = -1; /* the writer lets go of the old fd before it is closed below */
    pthread_mutex_unlock(&mu);
    usleep(150000);
    pthread_mutex_lock(&mu);
    if (pcm >= 0) close(pcm);
}

/* ---- the receiver started and ended ---- */

static void freq_save(void);

static void receiver_end(int release) { /* mu held */
    if (!rx.on && rx.play < 0) return;
    rx.on = 0, rx.paused = 0;
    load(-1);
    player_drop(release);
    freq_save();
    say("the receiver ended");
}

static void receiver_start(void) { /* mu held */
    rx.noplay = 0;
    if (rx.on) return;
    if (player_take()) {
        rx.noplay = 1;
        return;
    }
    rx.on = 1, rx.paused = 0;
    say("the receiver started");
}

/* ---- the dial ---- */

static long long land_at, warm_at; /* when the needle's rest is due, when a left stream cools */

static void freq_save(void) {
    mkdir(path("/mnt/mmc/Radio"), 0755), mkdir(path("/mnt/mmc/Radio/.local"), 0755);
    FILE *f = fopen(path(FREQ_FILE), "w");
    if (f) fprintf(f, "%d", rx.freq), fclose(f);
}

/* The needle moved (or the list changed): the receiver's carrier now, the stream it lands on LAND_MS later, a
 * stream it left loaded WARM_MS more, as patch/radio_tuner.c tune. mu held. */
static void retune(void) {
    land_at = now_ms() + LAND_MS;
    int s = rx.on ? source() : -1;
    if (s >= 0 && s == rx.feed) warm_at = 0;
    else if (rx.feed >= 0 && !warm_at) warm_at = now_ms() + WARM_MS;
    receive();
}

static void timers(void) { /* mu held */
    long long t = now_ms();
    if (land_at && t >= land_at) {
        land_at = 0;
        freq_save(); /* the needle at rest: where Radio starts next time */
        int s = rx.on ? source() : -1;
        if (s >= 0 && s != rx.feed) load(s), warm_at = 0;
    }
    if (warm_at && t >= warm_at) {
        warm_at = 0;
        if (rx.feed >= 0 && source() != rx.feed) load(-1);
    }
    /* ended is a clock reading made odd (0 is none), so it can be 1 ms past t */
    long long since = rx.ended && t > rx.ended ? (t - rx.ended) * 1000 / (second_ms > 0 ? second_ms : 1000) : 0;
    if (rx.feed >= 0 && !rx.pid && rx.ended && tuner_retry_due(&rx.tf, (unsigned)since)) decoder_start();
}

/* ---- the fetch ---- */

static char zip[8];
static struct {
    int pid, err;
    char text[512];
    int len, got; /* got: a list was read during this fetch */
    struct stat seen;
} fx = {.err = -1};
static void list_event(const char *state, const char *why);

static void fetch_start(void) {
    if (fx.pid > 0) kill(fx.pid, SIGKILL), waitpid(fx.pid, 0, 0);
    if (fx.err >= 0) close(fx.err);
    fx.pid = 0, fx.err = -1, fx.len = 0, fx.got = 0;
    unlink(path(LIST_FILE));
    memset(&fx.seen, 0, sizeof fx.seen);
    int e[2];
    if (pipe2(e, O_CLOEXEC)) return list_event("failed", "empty");
    pid_t pid = fork();
    if (!pid) {
        dup2(e[1], 2);
        if (zip[0]) execl(fetch_bin, fetch_bin, "--out", path(LIST_FILE), "--zip", zip, (char *)0);
        else execl(fetch_bin, fetch_bin, "--out", path(LIST_FILE), (char *)0);
        _exit(127);
    }
    close(e[1]);
    if (pid < 0) return close(e[0]), list_event("failed", "empty");
    fx.pid = pid, fx.err = e[0];
    fcntl(fx.err, F_SETFL, O_NONBLOCK);
    list_event("loading", "");
}

/* Q2NET/1's state: 1 connected, 0 not, -1 no answer */
static int online(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path(NET_SOCK));
    char l[LINE_MAX_];
    int r = -1;
    if (fd >= 0 && !connect(fd, (struct sockaddr *)&a, sizeof a) && write(fd, "Q2NET/1\nstatus\n", 15) == 15 &&
        !play_line(fd, l, sizeof l, 1000) && !play_line(fd, l, sizeof l, 1000) && !strncmp(l, "status ", 7))
        r = strstr(l, " state=connected") != 0;
    if (fd >= 0) close(fd);
    return r;
}

/* the list file new since it was last read: read, and the dial told */
static int list_take(void) {
    struct stat s;
    if (stat(path(LIST_FILE), &s) || (s.st_mtim.tv_sec == fx.seen.st_mtim.tv_sec && s.st_mtim.tv_nsec == fx.seen.st_mtim.tv_nsec &&
                                      s.st_size == fx.seen.st_size && s.st_ino == fx.seen.st_ino))
        return 0;
    fx.seen = s;
    pthread_mutex_lock(&mu);
    int was = rx.feed >= 0 ? st[rx.feed].freq : 0, n = list_read();
    rx.feed = -1;
    for (int i = 0; was && i < n_st; ++i)
        if (st[i].freq == was && st[i].url[0]) rx.feed = i; /* the stream loaded stays, if its station does */
    if (was && rx.feed < 0) load(-1);
    retune();
    pthread_mutex_unlock(&mu);
    if (n < 0) return 0;
    fx.got = 1;
    list_event(n ? "ready" : "failed", n ? "" : "empty");
    return 1;
}

static void fetch_poll(void) {
    if (fx.err >= 0) {
        char c[256];
        ssize_t r;
        while ((r = read(fx.err, c, sizeof c)) > 0)
            for (ssize_t i = 0; i < r && fx.len < (int)sizeof fx.text - 1; ++i) fx.text[fx.len++] = c[i];
        fx.text[fx.len] = 0;
    }
    if (fx.pid > 0 && !fx.got) list_take(); /* a cached list, written at once while a fresh one is fetched */
    int status;
    if (fx.pid <= 0 || waitpid(fx.pid, &status, WNOHANG) != fx.pid) return;
    fx.pid = 0;
    if (fx.err >= 0) close(fx.err), fx.err = -1;
    if (list_take() || fx.got) return; /* a newer list at the end, or the cached one stands */
    int net = online();
    list_event("failed", !net                                                             ? "offline"
                         : strstr(fx.text, "no location") || strstr(fx.text, "not a US ZIP") ? "place"
                                                                                           : "empty");
}

/* ---- the clients ---- */

static struct client {
    int fd, hello, watch;
    char buf[LINE_MAX_ + 1];
    int len;
} cl[CLIENTS];

static void client_say(struct client *c, const char *fmt, ...) {
    char b[2048];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, a);
    va_end(a);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    if (c->fd >= 0 && write(c->fd, b, (size_t)n) != n) close(c->fd), c->fd = -1;
}

static const char *state_word(void) { /* mu held */
    if (!rx.on) return rx.noplay ? "error" : "idle";
    if (rx.paused) return "paused";
    if (n_st < 0) return "loading";
    int here = at(rx.freq);
    if (!streams(here)) return "hiss";
    if (here != rx.feed) return "connecting"; /* it lands on it LAND_MS on */
    if (rx.tf.primed) return "playing";
    if (rx.tf.stalled) return "stalled";
    return rx.tf.tries > 0 && !rx.sounded ? "error" : "connecting";
}

/* The status line; what=1 its first half alone, the fields whose change is pushed to watchers (the place's changes
 * come as list lines). mu held. */
static void status_text(char *out, size_t room, int what) {
    int here = at(rx.freq), heard = here >= 0 && here == rx.feed;
    const station *s = here >= 0 ? &st[here] : 0;
    int n = snprintf(out, room, "status state=%s freq=%d call=%s name=%s city=%s title=%s receiver=%d", state_word(),
                     rx.freq, s ? enc(s->call) : "", s ? enc(s->name) : "", s ? enc(s->city) : "", heard ? enc(rx.title) : "",
                     rx.on);
    if (!what && n > 0 && (size_t)n < room) snprintf(out + n, room - (size_t)n, " zip=%s near=%s", zip, enc(near));
}

static void broadcast(const char *line) {
    for (int i = 0; i < CLIENTS; ++i)
        if (cl[i].fd >= 0 && cl[i].watch) client_say(&cl[i], "%s", line);
}

static char last_status[1200];

static void status_push(void) {
    char head[1200], line[1200];
    pthread_mutex_lock(&mu);
    status_text(head, sizeof head, 1);
    status_text(line, sizeof line, 0);
    pthread_mutex_unlock(&mu);
    if (!strcmp(head, last_status)) return;
    snprintf(last_status, sizeof last_status, "%s", head);
    broadcast(line);
}

static void list_event(const char *state, const char *why) {
    char l[128];
    snprintf(l, sizeof l, "list state=%s stations=%d why=%s", state, n_st < 0 ? 0 : n_st, why);
    status_push(); /* what changed before the list's line */
    broadcast(l);
}

static void zip_save(void) {
    mkdir(path("/mnt/mmc/Radio"), 0755), mkdir(path("/mnt/mmc/Radio/.local"), 0755);
    if (!zip[0]) return (void)unlink(path(ZIP_FILE));
    FILE *f = fopen(path(ZIP_FILE), "w");
    if (f) fputs(zip, f), fclose(f);
}

/* one command; mu not held */
static void command(struct client *c, char *line) {
    if (!c->hello) {
        char who[100];
        if (strcmp(line, "Q2RADIO/1")) return client_say(c, "err version"), close(c->fd), (void)(c->fd = -1);
        if (!q2perm_allowed(c->fd, path("/etc/passwd"), path("/etc/group"), "playback", who, sizeof who)) {
            say("refused %s: no playback permission", who); /* docs/platform/packages.md#users-and-groups */
            client_say(c, "err permission");
            close(c->fd), c->fd = -1;
            return;
        }
        c->hello = 1;
        return client_say(c, "Q2RADIO/1 ok");
    }
    char s[1200];
    if (!strcmp(line, "caps")) return client_say(c, "caps status stations place refresh tune seek pause resume stop watch");
    if (!strcmp(line, "watch")) return c->watch = 1, client_say(c, "ok");
    if (!strcmp(line, "status")) {
        pthread_mutex_lock(&mu);
        status_text(s, sizeof s, 0);
        pthread_mutex_unlock(&mu);
        return client_say(c, "%s", s);
    }
    if (!strcmp(line, "stations")) {
        if (n_st < 0) return client_say(c, "err none");
        for (int i = 0; i < n_st; ++i)
            client_say(c, "station freq=%d band=FM call=%s name=%s city=%s km=%d db=%d stream=%d", st[i].freq, enc(st[i].call),
                       enc(st[i].name), enc(st[i].city), (int)(st[i].km + 0.5f), st[i].db, st[i].url[0] != 0);
        return client_say(c, "ok");
    }
    if (!strncmp(line, "place zip ", 10)) {
        const char *z = line + 10;
        if (strlen(z) != 5 || strspn(z, "0123456789") != 5) return client_say(c, "err zip");
        snprintf(zip, sizeof zip, "%s", z);
        zip_save();
        client_say(c, "ok");
        return fetch_start();
    }
    if (!strcmp(line, "place here")) {
        zip[0] = 0;
        zip_save();
        client_say(c, "ok");
        return fetch_start();
    }
    if (!strcmp(line, "refresh")) return client_say(c, "ok"), fetch_start();
    if (!strncmp(line, "tune ", 5)) {
        char *e;
        long f = strtol(line + 5, &e, 10);
        if (*e || e == line + 5 || f < LO || f > HI) return client_say(c, "err tune");
        pthread_mutex_lock(&mu);
        receiver_start();
        rx.freq = (int)f;
        retune();
        pthread_mutex_unlock(&mu);
        return client_say(c, "ok");
    }
    if (!strcmp(line, "seek up") || !strcmp(line, "seek down")) {
        int d = line[5] == 'u' ? 1 : -1, best = -1;
        pthread_mutex_lock(&mu);
        for (int i = 0; i < n_st; ++i) /* the next station with a stream that way, as patch/radio_tuner.c seek */
            if (streams(i) && (d > 0 ? st[i].freq > rx.freq && (best < 0 || st[i].freq < st[best].freq)
                                     : st[i].freq < rx.freq && (best < 0 || st[i].freq > st[best].freq)))
                best = i;
        for (int i = 0, wrap = best < 0; wrap && i < n_st; ++i) /* round the band's end */
            if (streams(i) && (best < 0 || (d > 0 ? st[i].freq < st[best].freq : st[i].freq > st[best].freq))) best = i;
        if (best >= 0) receiver_start(), rx.freq = st[best].freq, retune();
        pthread_mutex_unlock(&mu);
        return best < 0 ? client_say(c, "err none") : client_say(c, "tuned freq=%d", st[best].freq);
    }
    if (!strcmp(line, "pause") || !strcmp(line, "resume")) {
        int p = line[0] == 'p';
        pthread_mutex_lock(&mu);
        if (rx.on && rx.paused != p) rx.paused = p, play_say(p ? "pause\n" : "resume\n"), receive();
        pthread_mutex_unlock(&mu);
        return client_say(c, "ok");
    }
    if (!strcmp(line, "stop")) {
        pthread_mutex_lock(&mu);
        receiver_end(1);
        rx.noplay = 0;
        pthread_mutex_unlock(&mu);
        return client_say(c, "ok");
    }
    char *sp = strchr(line, ' ');
    if (sp) *sp = 0;
    client_say(c, "err %s", line);
}

/* Q2PLAY/1's lines between answers: `focus lost` ends the receiver; the connection's end does too */
static void play_read(void) {
    pthread_mutex_lock(&mu);
    char b[256];
    ssize_t r = rx.play >= 0 ? read(rx.play, b, sizeof b) : 0;
    if (r <= 0) {
        say("Q2PLAY/1 went away");
        receiver_end(0);
    } else
        for (ssize_t i = 0; i < r; ++i) {
            if (b[i] != '\n') {
                if (rx.plen < LINE_MAX_ - 1) rx.pbuf[rx.plen++] = b[i];
                continue;
            }
            rx.pbuf[rx.plen] = 0, rx.plen = 0;
            if (!strncmp(rx.pbuf, "focus lost", 10)) {
                say("the player was taken: %s", rx.pbuf);
                receiver_end(0);
                break;
            }
        }
    pthread_mutex_unlock(&mu);
}

/* The socket is made under a second name, listened on and given its group, then renamed into place: a client that
 * sees WHERE can connect at once and finds it 0660, never a socket bound but not yet listening */
static int listen_on(const char *where) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if ((size_t)snprintf(a.sun_path, sizeof a.sun_path, "%s.new", where) >= sizeof a.sun_path) return say("%s: too long", where), -1;
    unlink(a.sun_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, CLIENTS)) return say("%s: %s", where, strerror(errno)), -1;
    q2perm_socket(a.sun_path, path("/etc/group"), "playback"); /* 0660, the playback group's */
    if (rename(a.sun_path, where)) return say("%s: %s", where, strerror(errno)), close(fd), -1;
    return fd;
}

static void on_term(int s) { (void)s, quitting = 1; }

int main(int argc, char **argv) {
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--fetch") && i + 1 < argc) fetch_bin = argv[++i];
        else if (!strcmp(argv[i], "--decoder") && i + 1 < argc) decoder_bin = argv[++i];
        else if (!strcmp(argv[i], "--second-ms") && i + 1 < argc) second_ms = atoi(argv[++i]);
        else return fprintf(stderr, "usage: q2tuner [--root DIR] [--fetch PROGRAM] [--decoder PROGRAM] [--second-ms N]\n"), 2;
    setvbuf(stderr, 0, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term), signal(SIGINT, on_term);
    for (int i = 0; i < CLIENTS; ++i) cl[i].fd = -1;
    rx.freq = DEFAULT_FREQ;
    char b[16] = "";
    FILE *f = fopen(path(FREQ_FILE), "r");
    if (f) b[fread(b, 1, sizeof b - 1, f)] = 0, fclose(f);
    if (atoi(b) >= LO && atoi(b) <= HI) rx.freq = atoi(b);
    b[0] = 0;
    if ((f = fopen(path(ZIP_FILE), "r"))) b[fread(b, 1, 6, f)] = 0, fclose(f);
    if (strlen(b) == 5 && strspn(b, "0123456789") == 5) snprintf(zip, sizeof zip, "%s", b);
    mkdir(path("/run/vamp"), 0755);
    int lfd = listen_on(path(SOCK));
    if (lfd < 0) return 1;
    fmrx_init(&radio, RATE, (unsigned)now_ms() | 1);
    pthread_t w;
    if (pthread_create(&w, 0, writer, 0)) return 1;
    pthread_mutex_lock(&mu);
    status_text(last_status, sizeof last_status, 1);
    pthread_mutex_unlock(&mu);
    fetch_start();
    while (!quitting) {
        struct pollfd p[5 + CLIENTS];
        int n = 0;
        pthread_mutex_lock(&mu);
        int room = RING - (rx.head - rx.tail) >= 2048;
        p[n++] = (struct pollfd){lfd, POLLIN, 0};
        p[n++] = (struct pollfd){room ? rx.out : -1, POLLIN, 0};
        p[n++] = (struct pollfd){rx.err, POLLIN, 0};
        p[n++] = (struct pollfd){rx.play, POLLIN, 0};
        p[n++] = (struct pollfd){fx.err, POLLIN, 0};
        pthread_mutex_unlock(&mu);
        for (int i = 0; i < CLIENTS; ++i) p[n++] = (struct pollfd){cl[i].fd, POLLIN, 0};
        poll(p, (nfds_t)n, room ? 50 : 10);
        if (p[0].revents & POLLIN) {
            int fd = accept4(lfd, 0, 0, SOCK_CLOEXEC);
            int k = 0;
            while (k < CLIENTS && cl[k].fd >= 0) ++k;
            if (fd >= 0 && k == CLIENTS) close(fd);
            else if (fd >= 0) cl[k] = (struct client){.fd = fd};
        }
        if (p[1].revents || p[2].revents) decoder_read(p[1].revents != 0, p[2].revents != 0);
        if (p[3].revents) play_read();
        fetch_poll();
        for (int i = 0; i < CLIENTS; ++i) {
            struct client *c = &cl[i];
            if (c->fd < 0 || !(p[5 + i].revents)) continue;
            ssize_t r = read(c->fd, c->buf + c->len, (size_t)(LINE_MAX_ - c->len));
            if (r <= 0) {
                close(c->fd), c->fd = -1;
                continue;
            }
            c->len += (int)r;
            char *nl;
            while (c->fd >= 0 && (nl = memchr(c->buf, '\n', (size_t)c->len))) {
                *nl = 0;
                if (nl > c->buf && nl[-1] == '\r') nl[-1] = 0;
                command(c, c->buf);
                status_push();
                c->len -= (int)(nl + 1 - c->buf);
                memmove(c->buf, nl + 1, (size_t)c->len);
            }
            if (c->fd >= 0 && c->len == LINE_MAX_) client_say(c, "err line"), close(c->fd), c->fd = -1;
        }
        pthread_mutex_lock(&mu);
        timers();
        pthread_mutex_unlock(&mu);
        status_push();
    }
    pthread_mutex_lock(&mu);
    receiver_end(1);
    pthread_mutex_unlock(&mu);
    quitting = 1;
    pthread_join(w, 0);
    unlink(path(SOCK));
    return 0;
}
