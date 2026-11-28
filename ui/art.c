/* Album covers for the rows of a list, and Cover Flow's textures (page_coverflow.c), from the thumbnails Cover Flow
 * keeps on the card (/mnt/mmc/.coverflow/<key>.jpg, 160 px JPEGs, patch/coverflow.c art_path), found by the same key,
 * tags_key(artist, album): FNV-1a over the artist, then the album, each closed by a multiply so
 * "ab" + "c" and "a" + "bc" differ. Cover Flow names an album by the artist of one of its songs,
 * so a row asks with each of its songs' artists in turn (ART_TRIES) and takes the first file there.
 * Until Cover Flow has made it, and for an album with none, a row shows the placeholder, a plain
 * card in Raised 2 (docs/oled-design.md).
 *
 * A JPEG is read and scaled off the loop, by one worker thread that touches files and its own
 * queue alone: a list asks for the covers it draws (art_cover), newest first so the rows in sight
 * win during a spin, and the loop is woken through a pipe (ui_watch) when one is ready, which
 * redraws the screen and has the lists ask their rows again (list_pictures_changed), as it does
 * when a cover a row may hold is let go. A script (main.c --script) reads them in place instead, so a picture it
 * saves is the same on every run. Kept: the last ART_KEPT covers asked for, at twice the row's
 * 40 px for a lean's room, and apart from them the ART_RING textures of Cover Flow's ring (art_texture), 160 by 160
 * as today's renderer holds them (patch/coverflow.c cf_decode: fitted whole, between black bars when not square).
 *
 * An album found with none is not asked again until Cover Flow's folder changes: demo makes the
 * thumbnails only once its Cover Flow page opens, so on a fresh card the rows are drawn before them. While one is known to
 * have none the idle worker looks at the folder's modification time every ART_LOOK_S, and when it
 * has moved, every album with none is asked again (the rows drawn again ask). ponytail: on FAT, whose
 * times are 2 s apart, a write within the window of the read that found none is seen at the next one.
 *
 * On Vamp OS (api_vamp), which has no demo to make the thumbnails, a texture with no file under any of its keys is
 * made by the worker (docs/ui-rewrite.md#cover-flow-plan): the cover Q2LIB/1's `art ID` names for the album's first
 * song (docs/platform/library.md), decoded and fitted to 160, then written into the cache under the first key exactly
 * as today's payload writes and reads it (patch/coverflow.c build_art, art_path, names_of), so the card's one cache
 * serves both systems: a baseline JPEG at <key>.jpg, written whole to a name of q2ui's own (<key>.jpg.q2ui, which the
 * payload's name_hash passes over) and renamed. A file already at <key>.jpg, the payload's empty "no art" marker
 * among them, is never written over, and q2ui deletes none. ponytail: the look for <key>.jpg and the rename are two
 * steps; only today's payload, never running beside q2ui on Vamp OS, writes the folder otherwise. Off Vamp OS the cache
 * is only read. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIW_ASSERT(x) ((void)0)
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "stb_image_write.h"
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

#include "q2ui.h"

#define ART_KEPT 48
#define ART_QUEUE 16 /* asked for and not yet read, a whole ring of textures among them; past it the oldest ask is
                        dropped, asked again when seen */
#define ART_SIDE 80
#define PLACEHOLDER 0x2c2c2e /* Raised 2 */
#define ART_LOOK_S 2
#define ART_SLOTS (ART_KEPT + ART_RING) /* the rows' slots, then the ring's */
#define ART_JPEG_Q 90 /* the cache's JPEG quality: 4:2:0, as the payload's ffmpeg thumbnails are (build_art) */
#define ART_ASK_MS 2000 /* how long the worker waits on Q2LIB/1's answer to `art` */

const char *art_dir = "/mnt/mmc/.coverflow";
int art_sync;
unsigned art_made, art_kept; /* covers made from Q2LIB/1, and of those the ones written into the cache */

enum { EMPTY, ASKED, HAVE, NONE };
static struct {
    unsigned key, keys[ART_TRIES];
    int n, state;
    int song;      /* a texture's album's first song, its cover made from it when the cache has none; -1 none */
    unsigned used; /* the ask's turn: the least recent goes when the room is needed */
    image_t *im;
} kept[ART_SLOTS];
static unsigned turn, seq;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t asked = PTHREAD_COND_INITIALIZER;
static int queue[ART_QUEUE], queued; /* kept[] slots, the newest last */
static int done[ART_SLOTS], ndone;   /* read by the worker, for the loop to take */
static int wake[2] = { -1, -1 }, started;
static int recheck;   /* the folder moved: the loop has the rows ask again */
static struct timespec seen_at; /* the folder's time when a slot was last found to have none */

static int any_none(void) { /* under the lock */
    for (int i = 0; i < ART_SLOTS; ++i)
        if (kept[i].state == NONE) return 1;
    return 0;
}
static struct timespec folder_time(void) {
    struct stat st;
    struct timespec none = { 0, 0 };
    if (stat(art_dir, &st)) return none;
#ifdef __APPLE__
    return st.st_mtimespec;
#else
    return st.st_mtim;
#endif
}

static unsigned fnv(unsigned h, const char *s) {
    for (; s && *s; ++s) h = (h ^ (unsigned char)*s) * 16777619u;
    return h * 16777619u;
}
unsigned art_key(const char *artist, const char *album) { return fnv(fnv(2166136261u, artist), album); }

/* A Cover Flow texture of src: fitted whole into TEX_SIDE square, centred between black bars when it is not square,
 * box filtered, and over black where it is not opaque (cf_decode composites over the page's black) */
static image_t *texture_of(const image_t *src) {
    int w = TEX_SIDE, h = TEX_SIDE;
    if (src->w > src->h) h = (int)((long)TEX_SIDE * src->h / src->w);
    if (src->h > src->w) w = (int)((long)TEX_SIDE * src->w / src->h);
    image_t *fit = image_fit(src, w > 0 ? w : 1, h > 0 ? h : 1), *tex = image_new(TEX_SIDE, TEX_SIDE);
    int x0 = (TEX_SIDE - fit->w) / 2, y0 = (TEX_SIDE - fit->h) / 2;
    for (int i = 0; i < TEX_SIDE * TEX_SIDE; ++i) tex->px[i] = 0xff000000u;
    for (int y = 0; y < fit->h; ++y)
        for (int x = 0; x < fit->w; ++x) {
            uint32_t p = fit->px[y * fit->w + x], a = p >> 24;
            uint32_t r = (p >> 16 & 0xff) * a / 255, g = (p >> 8 & 0xff) * a / 255, b = (p & 0xff) * a / 255;
            tex->px[(y0 + y) * TEX_SIDE + x0 + x] = 0xff000000u | r << 16 | g << 8 | b;
        }
    image_free(fit);
    return tex;
}

/* The first of keys whose file is there, read and scaled to side (a row's) or as a texture (TEX_SIDE); 0 for none. */
static image_t *read_cover(const unsigned *keys, int n, int side) {
    char path[300];
    for (int k = 0; k < n; ++k) {
        snprintf(path, sizeof path, "%s/%08x.jpg", art_dir, keys[k]);
        if (access(path, R_OK)) continue;
        image_t *full = image_load(path);
        image_t *fit = !full ? 0 : side == TEX_SIDE ? texture_of(full) : image_fit(full, side, side);
        image_free(full);
        if (fit) return fit;
    }
    return 0;
}

/* Q2LIB/1's file of song's cover (`art ID`) into out; 0 when it names none. The worker's: it waits up to ART_ASK_MS. */
static int art_file(int song, char *out, size_t room) {
    char path[300], q[64], buf[1024];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(path, sizeof path, "%s/lib.sock", api_dir);
    if (strlen(path) >= sizeof a.sun_path) return 0;
    strcpy(a.sun_path, path);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), n = snprintf(q, sizeof q, "Q2LIB/1\nart %d\n", song), got = 0;
    if (s < 0) return 0;
    struct timeval tv = { ART_ASK_MS / 1000, ART_ASK_MS % 1000 * 1000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (!connect(s, (struct sockaddr *)&a, sizeof a) && send(s, q, (size_t)n, MSG_NOSIGNAL) == n) {
        size_t len = 0;
        for (;;) {
            char *nl;
            while ((nl = memchr(buf, '\n', len))) { /* the hello, then the answer: `art id=ID file=PATH` or `err ...` */
                *nl = 0;
                if (!strncmp(buf, "art ", 4)) got = api_field(buf, "file", out, room) && *out;
                if (!strncmp(buf, "art ", 4) || !strncmp(buf, "err", 3)) goto out;
                len -= (size_t)(nl + 1 - buf);
                memmove(buf, nl + 1, len);
            }
            if (len == sizeof buf) len = 0; /* a line past 1 KB is no answer of art's */
            ssize_t r = recv(s, buf + len, sizeof buf - len, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            len += (size_t)r;
        }
    }
out:
    close(s);
    return got;
}

/* tex written into the cache as <key>.jpg, as today's payload names and reads it, unless a file is there already:
 * whole to q2ui's own name, then renamed; 1 when it was. */
static int cache_write(unsigned key, const image_t *tex) {
    char dst[300], tmp[310];
    snprintf(dst, sizeof dst, "%s/%08x.jpg", art_dir, key);
    snprintf(tmp, sizeof tmp, "%s.q2ui", dst);
    if (!access(dst, F_OK) || errno != ENOENT) return 0; /* there (an empty one is the payload's "no art"), or unknown */
    unsigned char *rgb = malloc((size_t)TEX_SIDE * TEX_SIDE * 3);
    if (!rgb) return 0;
    for (int i = 0; i < TEX_SIDE * TEX_SIDE; ++i)
        rgb[3 * i] = (unsigned char)(tex->px[i] >> 16), rgb[3 * i + 1] = (unsigned char)(tex->px[i] >> 8),
                  rgb[3 * i + 2] = (unsigned char)tex->px[i];
    mkdir(art_dir, 0755);
    int ok = stbi_write_jpg(tmp, TEX_SIDE, TEX_SIDE, 3, rgb, ART_JPEG_Q) != 0;
    free(rgb);
    struct stat st;
    ok = ok && !stat(tmp, &st) && st.st_size > 0 && access(dst, F_OK) && !rename(tmp, dst);
    if (!ok) unlink(tmp); /* q2ui's own half-written file, never a cover */
    return ok;
}

/* A texture made for an album the cache has none of: song's cover from Q2LIB/1, written into the cache under key */
static image_t *make_cover(unsigned key, int song) {
    char file[512];
    if (!api_vamp || song < 0 || !art_file(song, file, sizeof file)) return 0;
    image_t *full = image_load(file), *tex = full ? texture_of(full) : 0;
    image_free(full);
    if (!tex) return 0;
    __atomic_fetch_add(&art_made, 1, __ATOMIC_RELAXED);
    if (cache_write(key, tex)) __atomic_fetch_add(&art_kept, 1, __ATOMIC_RELAXED);
    return tex;
}

/* Slot's picture as the worker or a script reads it: the file under its keys, else on Vamp OS a texture made */
static image_t *slot_read(const unsigned *keys, int n, int big, int song) {
    image_t *im = read_cover(keys, n, big ? TEX_SIDE : ART_SIDE);
    return im || !big ? im : make_cover(keys[0], song);
}

static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!queued) {
            if (!any_none()) {
                pthread_cond_wait(&asked, &lock);
                continue;
            }
            /* albums with none: the folder looked at every ART_LOOK_S while nothing is asked */
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += ART_LOOK_S;
            if (pthread_cond_timedwait(&asked, &lock, &until) == 0 || queued) continue;
            struct timespec t = folder_time();
            if (t.tv_sec == seen_at.tv_sec && t.tv_nsec == seen_at.tv_nsec) continue;
            for (int i = 0; i < ART_SLOTS; ++i)
                if (kept[i].state == NONE) kept[i].state = EMPTY;
            recheck = 1;
            char c = 1;
            if (write(wake[1], &c, 1) < 0) {}
        }
        int slot = queue[--queued];
        unsigned keys[ART_TRIES], key = kept[slot].key;
        int n = kept[slot].n, song = kept[slot].song;
        memcpy(keys, kept[slot].keys, sizeof keys);
        pthread_mutex_unlock(&lock);
        struct timespec t = folder_time(); /* before the read: a write after it moves the time on */
        image_t *im = slot_read(keys, n, slot >= ART_KEPT, song);
        pthread_mutex_lock(&lock);
        if (kept[slot].key == key && kept[slot].state == ASKED) { /* still the same ask */
            kept[slot].im = im, kept[slot].state = im ? HAVE : NONE;
            if (!im) seen_at = t;
            im = 0;
            done[ndone++] = slot;
        }
        pthread_mutex_unlock(&lock);
        image_free(im);
        char c = 1;
        if (write(wake[1], &c, 1) < 0) {} /* the pipe full: the loop is to read it anyway */
    }
    return 0;
}

/* the worker's covers are in: a row's, the screen again, as they may be anywhere on it; one of the ring's that has a
 * picture, art_seq moved for Cover Flow to draw its band again (one found with none changes nothing drawn) */
static void arrived(void) {
    char buf[64];
    while (read(wake[0], buf, sizeof buf) > 0) {}
    pthread_mutex_lock(&lock);
    int rows = recheck, ring = 0;
    for (int i = 0; i < ndone; ++i)
        if (done[i] < ART_KEPT)
            rows = 1;
        else
            ring |= kept[done[i]].state == HAVE;
    ndone = recheck = 0;
    pthread_mutex_unlock(&lock);
    if (rows || ring) ++seq;
    if (rows) list_pictures_changed(), ui_mark_all();
}
unsigned art_seq(void) { return seq; }

static const image_t *placeholder(int side) {
    static image_t *im[2];
    image_t **at = &im[side == TEX_SIDE];
    if (!*at) {
        *at = image_new(side, side);
        for (int i = 0; i < side * side; ++i) (*at)->px[i] = 0xff000000u | PLACEHOLDER;
    }
    return *at;
}
const image_t *art_placeholder(void) { return placeholder(TEX_SIDE); }

/* The worker and its pipe, once; with neither, covers are read in place. */
static void start(void) {
    started = 1;
    pthread_t t;
    if (pipe(wake)) {
        art_sync = 1;
        return;
    }
    for (int k = 0; k < 2; ++k) fcntl(wake[k], F_SETFL, O_NONBLOCK), fcntl(wake[k], F_SETFD, FD_CLOEXEC);
    if (pthread_create(&t, 0, worker, 0)) {
        art_sync = 1;
        return;
    }
    pthread_detach(t);
    ui_watch(wake[0], arrived);
}

/* The picture under keys among slots [from, to), asked for when not; 0 while there is none to show */
static const image_t *ask(const unsigned *keys, int n, int from, int to, int song) {
    if (!started && !art_sync) start();
    pthread_mutex_lock(&lock);
    int at = -1, oldest = from;
    for (int i = from; i < to; ++i) {
        if (kept[i].state != EMPTY && kept[i].key == keys[0]) at = i;
        if (kept[i].used < kept[oldest].used) oldest = i;
    }
    if (at >= 0) { /* read, being read, or known to have none */
        kept[at].used = ++turn;
        const image_t *im = kept[at].state == HAVE ? kept[at].im : 0;
        pthread_mutex_unlock(&lock);
        return im;
    }
    /* a new ask in the least recent slot; one the worker has in hand finds its slot changed and
     * drops what it read */
    at = oldest;
    for (int q = 0; q < queued; ++q)
        if (queue[q] == at) memmove(queue + q, queue + q + 1, (size_t)(--queued - q) * sizeof *queue);
    if (kept[at].im) image_free(kept[at].im), list_pictures_changed(), ++seq; /* a row or the ring may still hold it */
    kept[at].im = 0, kept[at].key = keys[0], kept[at].n = n, kept[at].used = ++turn, kept[at].state = ASKED;
    kept[at].song = song;
    memcpy(kept[at].keys, keys, (size_t)n * sizeof *keys);
    if (art_sync) {
        image_t *im = slot_read(keys, n, at >= ART_KEPT, song);
        kept[at].im = im, kept[at].state = im ? HAVE : NONE;
        pthread_mutex_unlock(&lock);
        return im;
    }
    if (queued == ART_QUEUE) { /* the oldest ask dropped: asked again when its row is drawn */
        kept[queue[0]].state = EMPTY;
        memmove(queue, queue + 1, (size_t)--queued * sizeof *queue);
    }
    queue[queued++] = at;
    pthread_cond_signal(&asked);
    pthread_mutex_unlock(&lock);
    return 0;
}

const image_t *art_cover(const unsigned *keys, int n) {
    if (n <= 0) return placeholder(ART_SIDE);
    const image_t *im = ask(keys, n > ART_TRIES ? ART_TRIES : n, 0, ART_KEPT, -1);
    return im ? im : placeholder(ART_SIDE);
}

const image_t *art_texture(const unsigned *keys, int n, int song) {
    if (n <= 0) return 0;
    return ask(keys, n > ART_TRIES ? ART_TRIES : n, ART_KEPT, ART_SLOTS, song);
}
