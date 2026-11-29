/* ui/q2spot.c's own checks, built with the address and undefined-behaviour sanitizers (ui/Makefile q2spot-test) and
 * run by test/ui.py's cardapp group: a card app's reply is hostile input to a program running as root, so the parser
 * is held to every bound on cases written for each, then fuzzed (FUZZ_N random and mutated replies, each in a buffer
 * of exactly its length and the one byte the parser may write, so a read past it stops the run); the client is run
 * against servers that misbehave (a reply past 64 KiB, one that never ends, another id, none).
 *
 *     q2spot-test [N]     N fuzz cases (FUZZ_N); prints a line a check and "fuzz N cases, M parsed"
 *
 * The loop's few calls the client makes are stood in for here: the watch is kept, not polled (q2spot_wait polls). */
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "q2ui.h"

#define FUZZ_N 5000

static uint64_t fake_us = 1000000;
uint64_t ui_time(void) { return fake_us; }
uint64_t mono_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
void ui_watch(int fd, void (*fn)(void)) { (void)fd, (void)fn; }
void ui_unwatch(int fd) { (void)fd; }
void ui_wake_ms(unsigned ms) { (void)ms; }

static int failed;
static void check(const char *what, int ok, const char *fmt, ...) {
    printf("%s %s", ok ? "ok  " : "FAIL", what);
    if (!ok && fmt) {
        va_list ap;
        va_start(ap, fmt);
        printf(": ");
        vprintf(fmt, ap);
        va_end(ap);
    }
    printf("\n");
    failed |= !ok;
}

/* text parsed from a buffer of exactly its length and one more byte */
static int parse(const char *text, size_t len, q2spot_reply *r) {
    static char *buf;
    free(buf);
    buf = malloc(len + 1);
    memcpy(buf, text, len);
    return q2spot_parse(buf, len, r);
}
static int parses(const char *text) {
    q2spot_reply r;
    return !parse(text, strlen(text), &r);
}

static char big[2 * Q2SPOT_REPLY_MAX];
/* a reply of n rows, each title tlen bytes */
static const char *rows_of(int n, int tlen) {
    size_t at = (size_t)snprintf(big, sizeof big, "Q2SPOT/1\n1\tok\t\t\n");
    for (int i = 0; i < n && at + 300 < sizeof big; ++i) {
        at += (size_t)snprintf(big + at, sizeof big - at, "list\tu%d\t", i);
        memset(big + at, 'a', (size_t)tlen), at += (size_t)tlen;
        at += (size_t)snprintf(big + at, sizeof big - at, "\t\t\t\n");
    }
    return big;
}

static void parser(void) {
    q2spot_reply r;
    const char *good = "Q2SPOT/1\n7\tok\tHello%09there\tc%251\nlist\tsub\tA%0Atitle\tSub\tctx\t\naction\tping\tPing\t\t\t";
    int ok = !parse(good, strlen(good), &r);
    check("a reply is cut into its header and rows, the escapes undone, a last line without LF taken", ok && r.n == 2 &&
          !strcmp(r.id, "7") && !strcmp(r.message, "Hello\tthere") && !strcmp(r.cursor, "c%1") &&
          !strcmp(r.row[0].title, "A\ntitle") && !strcmp(r.row[1].uri, "ping") && !*r.row[1].position, "n %d", r.n);
    check("a header alone is a reply of no rows", parses("Q2SPOT/1\n1\tok\t\t\n"), 0);
    static const struct {
        const char *what, *text;
    } bad[] = {
        { "no Q2SPOT/1 line", "1\tok\t\t\n" },
        { "the Q2SPOT/1 line alone", "Q2SPOT/1\n" },
        { "another version", "Q2SPOT/2\n1\tok\t\t\n" },
        { "a short header", "Q2SPOT/1\n1\tok\t\n" },
        { "an overlong header", "Q2SPOT/1\n1\tok\t\t\t\n" },
        { "a short row", "Q2SPOT/1\n1\tok\t\t\nlist\ta\tb\tc\td\n" },
        { "an overlong row", "Q2SPOT/1\n1\tok\t\t\nlist\ta\tb\tc\td\te\tf\n" },
        { "a blank line", "Q2SPOT/1\n1\tok\t\t\n\n" },
        { "a % with no digits", "Q2SPOT/1\n1\tok\t%\t\n" },
        { "a % with one digit at the end", "Q2SPOT/1\n1\tok\t\t%4" },
        { "a % with a non-hex digit", "Q2SPOT/1\n1\tok\t%4g\t\n" },
        { "an escaped NUL", "Q2SPOT/1\n1\tok\ta%00b\t\n" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        char what[96];
        snprintf(what, sizeof what, "malformed: %s", bad[i].what);
        check(what, !parses(bad[i].text), 0);
    }
    static const char nul[] = "Q2SPOT/1\n1\tok\ta\0b\t\n";
    check("malformed: a raw NUL in a field", parse(nul, sizeof nul - 1, &r) != 0, 0);
    check("50 rows are a reply, 51 are not", parses(rows_of(50, 8)) && !parses(rows_of(51, 8)), 0);
    check("a 255-byte title is a reply, 256 bytes are not", parses(rows_of(1, 255)) && !parses(rows_of(1, 256)), 0);
    char line[2200];
    snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t%0120d\t\n", 0);
    int m120 = parses(line);
    snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t%0121d\t\n", 0);
    check("a 120-byte message is a reply, 121 bytes are not", m120 && !parses(line), 0);
    snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t\t%01024d\n", 0);
    int c1024 = parses(line);
    snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t\t%01025d\n", 0);
    check("a 1 KiB cursor is a reply, a byte more is not", c1024 && !parses(line), 0);
    snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t\t\nlist\t%01025d\tt\t\t\t\n", 0);
    check("malformed: a uri past Q2SPOT_URI_MAX", !parses(line), 0);
    snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t\t\nlist\tu\tt\t\t%01025d\t\n", 0);
    check("malformed: a context past Q2SPOT_URI_MAX", !parses(line), 0);
    snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t\t\n%016d\tu\tt\t\t\t\n", 0);
    check("malformed: a kind past Q2SPOT_KIND_MAX", !parses(line), 0);
    snprintf(line, sizeof line, "Q2SPOT/1\n%011d\tok\t\t\n", 1);
    check("malformed: an id past Q2SPOT_ID_MAX", !parses(line), 0);
    /* a title of 255 bytes written as escapes, 765 on the wire: the bound is the decoded length */
    size_t at = (size_t)snprintf(line, sizeof line, "Q2SPOT/1\n1\tok\t\t\nlist\tu\t");
    for (int i = 0; i < 255; ++i) at += (size_t)snprintf(line + at, sizeof line - at, "%%41");
    snprintf(line + at, sizeof line - at, "\t\t\t\n");
    check("a title's bound counts its bytes once decoded", parses(line), 0);
    /* rows within every bound, 2 KiB each (a 1 KiB uri and context): 31 of them fit 64 KiB, 33 do not */
    size_t wide[2];
    for (int k = 0; k < 2; ++k) {
        at = (size_t)snprintf(big, sizeof big, "Q2SPOT/1\n1\tok\t\t\n");
        for (int i = 0; i < (k ? 33 : 31); ++i) {
            big[at++] = 'l', big[at++] = '\t';
            memset(big + at, 'u', 1000), at += 1000;
            at += (size_t)snprintf(big + at, sizeof big - at, "\tt\t\t");
            memset(big + at, 'c', 1000), at += 1000;
            at += (size_t)snprintf(big + at, sizeof big - at, "\t\n");
        }
        wide[k] = at;
    }
    int fits = wide[0] <= Q2SPOT_REPLY_MAX && !parse(big, wide[0], &r) && r.n == 31; /* big holds the 33's: parse the 31's prefix */
    check("a well-formed reply past 64 KiB is refused, one under it taken", wide[1] > Q2SPOT_REPLY_MAX &&
          parse(big, wide[1], &r) != 0 && fits, "%zu %zu", wide[0], wide[1]);
}

static void encoder(void) {
    char tail[64] = "";
    int a = q2spot_put(tail, sizeof tail, "a\tb%c\r\nd");
    check("an argument goes with its tab, % and line breaks escaped", a && !strcmp(tail, "\ta%09b%25c%0D%0Ad"), "%s", tail);
    char small[16] = "\tkeep";
    int b = q2spot_put(small, sizeof small, "far too long for it");
    check("one past the room is refused, the tail as it was", !b && !strcmp(small, "\tkeep"), "%s", small);
    static const struct {
        const char *path;
        int yes;
    } card[] = { { "/mnt/mmc/Music/a.flac", 1 }, { "/mnt/mmc/Music/", 1 }, { "/mnt/mmc/..x/a", 1 }, { "/mnt/mmc", 0 },
                 { "/mnt/mmcx/a", 0 }, { "/etc/passwd", 0 }, { "/mnt/mmc/../etc/passwd", 0 }, { "/mnt/mmc/a/../../etc", 0 },
                 { "/mnt/mmc/./a", 0 }, { "/mnt/mmc/a/..", 0 }, { "mnt/mmc/a", 0 }, { "", 0 } };
    int all = 1;
    for (unsigned i = 0; i < sizeof card / sizeof *card; ++i)
        if (q2spot_card_path(card[i].path) != card[i].yes) all = 0, printf("  %s\n", card[i].path);
    check("a card path is under /mnt/mmc/ with no . or .. segment", all, 0);
}

/* ---- the fuzz ---- */
static unsigned seed = 12345;
static unsigned rnd(void) { return seed = seed * 1103515245u + 12345u, seed >> 8; }
static int fuzz_one(char *text, size_t len, int *parsed) {
    q2spot_reply r;
    char *buf = malloc(len + 1);
    memcpy(buf, text, len);
    int ok = !q2spot_parse(buf, len, &r);
    int sound = 1;
    if (ok) {
        static const size_t max[6] = { Q2SPOT_KIND_MAX, Q2SPOT_URI_MAX, Q2SPOT_TITLE_MAX, Q2SPOT_TITLE_MAX, Q2SPOT_URI_MAX,
                                       Q2SPOT_KIND_MAX };
        const char *head[4] = { r.id, r.status, r.message, r.cursor };
        const size_t hmax[4] = { Q2SPOT_ID_MAX, Q2SPOT_STATUS_MAX, Q2SPOT_MESSAGE_MAX, Q2SPOT_CURSOR_MAX };
        sound = r.n >= 0 && r.n <= Q2SPOT_ROWS;
        for (int k = 0; k < 4; ++k) sound &= head[k] >= buf && head[k] <= buf + len && strlen(head[k]) <= hmax[k];
        for (int i = 0; i < r.n && sound; ++i) {
            const char *f[6] = { r.row[i].kind, r.row[i].uri, r.row[i].title, r.row[i].sub, r.row[i].context, r.row[i].position };
            for (int k = 0; k < 6; ++k) sound &= f[k] >= buf && f[k] <= buf + len && strlen(f[k]) <= max[k];
        }
        ++*parsed;
    }
    free(buf);
    return sound;
}
static void fuzz(int n) {
    static char text[Q2SPOT_REPLY_MAX + 2];
    static const char alphabet[] = "\t\n%%0aZ9fF\r ";
    const char *seeds[] = { "Q2SPOT/1\n7\tok\tHi\tc1\nlist\tsub\tTitle\tSub\tctx\t\naction\tping\tPing\t\t\thold\n",
                            rows_of(50, 40), "Q2SPOT/1\n1\terror\tServer%20down\t\n" };
    int parsed = 0, sound = 1;
    for (int i = 0; i < n; ++i) {
        size_t len;
        if (i % 4 == 0) { /* random bytes, the framing's own weighted in, after the right first line or not */
            len = rnd() % (i % 400 == 0 ? Q2SPOT_REPLY_MAX + 2 : 600);
            size_t from = rnd() % 2 ? 9 : 0;
            if (from) memcpy(text, "Q2SPOT/1\n", 9);
            for (size_t k = from; k < len; ++k) text[k] = rnd() % 3 ? alphabet[rnd() % (sizeof alphabet - 1)] : (char)rnd();
            if (len < from) len = from;
        } else { /* a good reply mutated: bytes changed, put in, taken out, a stretch doubled */
            const char *s = seeds[rnd() % 3];
            len = strlen(s);
            memcpy(text, s, len);
            for (int m = 1 + (int)(rnd() % 6); m-- && len;) {
                size_t at = rnd() % len;
                switch (rnd() % 4) {
                case 0: text[at] = rnd() % 2 ? alphabet[rnd() % (sizeof alphabet - 1)] : (char)rnd(); break;
                case 1:
                    if (len < sizeof text - 1) memmove(text + at + 1, text + at, len - at), text[at] = alphabet[rnd() % (sizeof alphabet - 1)], ++len;
                    break;
                case 2: memmove(text + at, text + at + 1, len - at - 1), --len; break;
                default: {
                    size_t k = rnd() % 64;
                    if (at + k > len) k = len - at;
                    if (len + k < sizeof text) memmove(text + at + k, text + at, len - at), len += k;
                }
                }
            }
        }
        sound &= fuzz_one(text, len, &parsed);
    }
    printf("fuzz %d cases, %d parsed\n", n, parsed);
    check("every fuzzed reply is refused or within every bound, and none is read past its end", sound, 0);
}

/* ---- the client against servers that misbehave ---- */
static char dir[64];
static int last_how = -1, last_n = -1;
static char last_title[64];
static void got(void *ctx, int how, q2spot_reply *r) {
    (void)ctx;
    last_how = how, last_n = r ? r->n : -1;
    snprintf(last_title, sizeof last_title, "%s", r && r->n ? r->row[0].title : "");
    if (r) free(r->buf);
}
/* a server on app's socket that reads the request whole and answers as `how` says, once, in a child */
static pid_t serve(const char *app, const char *how) {
    char path[128];
    snprintf(path, sizeof path, "%s/q2-%s.browse.sock", dir, app);
    unlink(path);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 1)) return -1;
    pid_t pid = fork();
    if (pid) {
        close(s);
        return pid;
    }
    int c = accept(s, 0, 0);
    char req[Q2SPOT_REQ_MAX], id[16] = "";
    size_t n = 0;
    for (ssize_t k; (k = read(c, req + n, sizeof req - 1 - n)) > 0;) n += (size_t)k;
    req[n] = 0;
    sscanf(req, "Q2SPOT/1\n%15[0-9]", id);
    char out[256];
    if (!strcmp(how, "good"))
        snprintf(out, sizeof out, "Q2SPOT/1\n%s\tok\t\t\nlist\tu\tFine\t\t\t\n", id), write(c, out, strlen(out));
    else if (!strcmp(how, "otherid"))
        snprintf(out, sizeof out, "Q2SPOT/1\n%s9\tok\t\t\nlist\tu\tWrong\t\t\t\n", id), write(c, out, strlen(out));
    else if (!strcmp(how, "huge")) {
        static char pad[Q2SPOT_REPLY_MAX + 4096]; /* well past it: a read not held to the bound would overrun */
        memset(pad, 'a', sizeof pad);
        snprintf(out, sizeof out, "Q2SPOT/1\n%s\tok\t\t\n", id);
        memcpy(pad, out, strlen(out));
        write(c, pad, sizeof pad);
    } else if (!strcmp(how, "never")) {
        write(c, "Q2SPOT/1\n", 9);
        pause(); /* never closes: the parent ends it */
    }
    _exit(0);
}
static void client(void) {
    snprintf(dir, sizeof dir, "/tmp/q2spot-test-%d", (int)getpid());
    mkdir(dir, 0700);
    q2spot_dir = dir;
    q2spot_send("none", "menu", "", got, 0);
    check("no socket: told at once, Q2SPOT_NOSOCK", last_how == Q2SPOT_NOSOCK, "%d", last_how);
    static const struct {
        const char *how;
        int want;
        const char *what;
    } cases[] = {
        { "good", Q2SPOT_OK, "a good reply is taken" },
        { "otherid", Q2SPOT_FAIL, "a reply under another id is refused" },
        { "huge", Q2SPOT_FAIL, "a reply past 64 KiB is refused, nothing past the bound read" },
        { "silent", Q2SPOT_FAIL, "a connection closed with no reply is a failure" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        pid_t pid = serve("t", cases[i].how);
        last_how = -1;
        q2spot_ask *a = q2spot_send("t", "menu", "", got, 0);
        q2spot_wait(3000);
        check(cases[i].what, a && last_how == cases[i].want && (cases[i].want != Q2SPOT_OK || !strcmp(last_title, "Fine")),
              "%d", last_how);
        waitpid(pid, 0, 0);
    }
    pid_t pid = serve("t", "never");
    last_how = -1;
    q2spot_send("t", "menu", "", got, 0);
    q2spot_wait(300);
    int still = last_how == -1 && q2spot_asking() == 1;
    fake_us += (uint64_t)Q2SPOT_WAIT_MS * 1000u - 1;
    q2spot_step();
    int before = last_how == -1;
    fake_us += 2;
    q2spot_step();
    check("a reply that never ends is given up at Q2SPOT_WAIT_MS on the frame's clock, not before", still && before &&
          last_how == Q2SPOT_FAIL && !q2spot_asking(), "%d %d %d", still, before, last_how);
    kill(pid, SIGKILL), waitpid(pid, 0, 0);
    pid = serve("t", "good");
    q2spot_ask *a = q2spot_send("t", "menu", "", got, 0);
    last_how = -1;
    q2spot_cancel(a);
    q2spot_wait(300);
    check("a cancelled ask is never told", last_how == -1 && !q2spot_asking(), "%d", last_how);
    waitpid(pid, 0, 0);
    char path[128];
    snprintf(path, sizeof path, "%s/q2-t.browse.sock", dir);
    unlink(path), rmdir(dir);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    parser();
    encoder();
    fuzz(argc > 1 ? atoi(argv[1]) : FUZZ_N);
    client();
    printf("q2spot: %s\n", failed ? "FAILED" : "all checks passed");
    return failed;
}
