/* q2ini.h: one key of stock's settings file, /mnt/data/config.ini (docs/internals.md#configini), written the one way
 * every VampOS service writes it (docs/vamp-os.md#user-data): q2gate (q2ui's settings), q2btd (BTNAME, BTRELAY) and
 * q2playd (the volume, the play mode, EQFLAG). Each rewrites the file whole and renames it into place, so two writes
 * at once would each start from the same old file and the later rename would drop the other's change. So each takes
 * an exclusive flock(2) on config.ini.lock beside it around the read, the change and the rename: a second writer waits
 * for the first's rename and reads its file. The kernel lets the lock go when its holder ends, so a writer that dies
 * holding it stops nobody. Readers take no lock: a rename puts the whole new file in place at once.
 *
 * The file's bytes are what stock and today's Vamp read after a boot back: the key's first line in its section
 * rewritten up to its own line end, else a line after the section's header, else the section at the end, each new
 * line ending as the file's first does (CRLF or LF); every other byte as it was, keys nobody here knows included.
 *
 * Q2INI_HOOK() runs between the read and the rename, for test/ini.py to hold two writers' windows open at once. */
#ifndef Q2INI_H
#define Q2INI_H

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#ifndef Q2INI_HOOK
#define Q2INI_HOOK()
#endif

/* the whole file, NUL-ended; "" with none; 0 out of memory */
static inline char *q2ini_text(const char *file) {
    FILE *f = fopen(file, "rb");
    char *t = 0;
    size_t n = 0, room = 0;
    for (size_t k; f;) {
        if (n + 4097 > room) {
            char *m = (char *)realloc(t, room = room ? room * 2 : 8192);
            if (!m) return free(t), fclose(f), (char *)0;
            t = m;
        }
        if (!(k = fread(t + n, 1, room - n - 1, f))) break;
        n += k;
    }
    if (f) fclose(f);
    if (!t && !(t = (char *)malloc(1))) return 0;
    t[n] = 0;
    return t;
}

/* KEY=value in [SECTION] of file: 0 written, 1 already so (nothing written), -1 not written (a CR or LF in the value,
 * the lock, the file or its rename refused) */
static inline int q2ini_set(const char *file, const char *section, const char *key, const char *value) {
    char lock[600], tmp[600];
    if (strpbrk(value, "\r\n")) return -1;
    snprintf(lock, sizeof lock, "%s.lock", file);
    snprintf(tmp, sizeof tmp, "%s.%ld", file, (long)getpid());
    int lk = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lk < 0 || flock(lk, LOCK_EX)) return lk >= 0 ? close(lk), -1 : -1;
    char *t = q2ini_text(file), *at = 0, *end = 0, *after = 0;
    if (!t) return close(lk), -1;
    size_t k = strlen(key), sl = strlen(section), vl = strlen(value);
    const char *eol = 0;
    int in = 0;
    for (char *l = t; *l;) {
        char *e = l + strcspn(l, "\r\n"), *next = e + (*e == '\r') + (e[*e == '\r'] == '\n');
        if (!eol && *e) eol = *e == '\r' ? "\r\n" : "\n";
        if (*l == '[') {
            in = (size_t)(e - l) == sl + 2 && !strncmp(l + 1, section, sl) && l[sl + 1] == ']';
            if (in && !after) after = next;
        } else if (in && !at && !strncmp(l, key, k) && l[k] == '=') at = l, end = e;
        l = next;
    }
    if (!eol) eol = "\n";
    if (at && (size_t)(end - at) == k + 1 + vl && !memcmp(at + k + 1, value, vl)) return free(t), close(lk), 1;
    FILE *f = fopen(tmp, "wb");
    if (!f) return free(t), close(lk), -1;
    if (at) fprintf(f, "%.*s%s=%s%s", (int)(at - t), t, key, value, end);
    else if (after) /* a header with no line end, the file's last, is given one */
        fprintf(f, "%.*s%s%s=%s%s%s", (int)(after - t), t, after > t && (after[-1] == '\n' || after[-1] == '\r') ? "" : eol, key,
                value, eol, after);
    else fprintf(f, "%s%s[%s]%s%s=%s%s", t, *t && t[strlen(t) - 1] != '\n' ? eol : "", section, eol, key, value, eol);
    free(t);
    int bad = fflush(f) || fsync(fileno(f));
    bad |= fclose(f);
    Q2INI_HOOK();
    if (bad || rename(tmp, file)) return unlink(tmp), close(lk), -1;
    close(lk); /* the lock let go: the next writer reads this file */
    return 0;
}

/* q2ini_set with a number */
static inline int q2ini_set_int(const char *file, const char *section, const char *key, int v) {
    char b[16];
    snprintf(b, sizeof b, "%d", v);
    return q2ini_set(file, section, key, b);
}

#endif
