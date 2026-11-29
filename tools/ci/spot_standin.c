/* A card app standing in for page_shot.py's card-app page (tools/ci/page_shot.py): a Q2SPOT/1 server
 * (docs/librespot.md) on /tmp/q2-cardtest.browse.sock that answers each request with the file
 * /mnt/mmc/.cardtest/r/<op>, its first "@" the request's id, so today's payload draws a card app's page from a reply
 * the test chooses. Built for the Q2 by page_shot.py with the project's toolchain, static, and put on the leased
 * emulator's card; never committed built. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(void) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    strcpy(a.sun_path, "/tmp/q2-cardtest.browse.sock");
    unlink(a.sun_path);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4)) return 1;
    FILE *pid = fopen("/tmp/q2-cardtest.pid", "w");
    if (pid) fprintf(pid, "%d\n", (int)getpid()), fclose(pid);
    static char req[8192], out[65536], with_id[65536];
    for (;;) {
        int c = accept(s, 0, 0);
        if (c < 0) continue;
        char id[16] = "", op[64] = "", path[128];
        size_t n = 0;
        for (ssize_t k; n < sizeof req - 1 && (k = read(c, req + n, sizeof req - 1 - n)) > 0;) n += (size_t)k;
        req[n] = 0;
        sscanf(req, "Q2SPOT/1\n%15[0-9]\t%63[^\t\n]", id, op);
        snprintf(path, sizeof path, "/mnt/mmc/.cardtest/r/%s", op);
        FILE *f = strchr(op, '/') ? 0 : fopen(path, "r");
        size_t m = f ? fread(out, 1, sizeof out - 1, f) : 0;
        if (f) fclose(f);
        out[m] = 0;
        char *at = strchr(out, '@');
        if (at) *at = 0, snprintf(with_id, sizeof with_id, "%s%s%s", out, id, at + 1);
        else snprintf(with_id, sizeof with_id, "%s", out);
        if (write(c, with_id, strlen(with_id)) < 0) {
        }
        close(c);
    }
}
