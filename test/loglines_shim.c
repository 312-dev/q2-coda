/* test/loglines.py's stand-in for a second service writing into the same log. LD_PRELOADed into a service, it makes
 * fd 2 a packet-mode pipe before main (pipe2's O_DIRECT: each write(2) is one packet, and a read takes one whole), and
 * a forked relay copies each packet to the service's real stderr, then writes the line "OTHER: x" after any packet
 * that did not end in a newline. A service that writes one log line in several write(2) calls so has a foreign line
 * inside it, as a log shared by several services can. A pipe rather than an interposed write(): glibc's stdio
 * writes through its own internal call, which LD_PRELOAD cannot reach. The relay ends when the last writer has gone. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

static void put(int fd, const char *b, ssize_t n) {
    while (n > 0) {
        ssize_t w = write(fd, b, (size_t)n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        b += w, n -= w;
    }
}

__attribute__((constructor)) static void relay(void) {
    unsetenv("LD_PRELOAD"); /* the service's own children write as themselves */
    int p[2];
    if (pipe2(p, O_DIRECT)) return;
    pid_t pid = fork();
    if (pid < 0) return (void)close(p[0]), (void)close(p[1]);
    if (pid == 0) {
        close(p[1]);
        static char b[65536];
        for (;;) {
            ssize_t n = read(p[0], b, sizeof b);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) _exit(0);
            put(2, b, n);
            if (b[n - 1] != '\n') put(2, "OTHER: x\n", 9);
        }
    }
    close(p[0]);
    dup2(p[1], 2);
    close(p[1]);
}
