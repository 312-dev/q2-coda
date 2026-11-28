/* A QR code of a text (ISO/IEC 18004): Guest Play's hotspot join code, the standard Wi-Fi form
 * "WIFI:T:WPA;S:...;P:...;;" (docs/platform/guest.md, hotspot_qr). Byte mode, error correction level M as
 * today's payload asks libqrencode for (patch/ui_kit.c ui_qr), the smallest version from 1 to 10 that holds it
 * (213 bytes at most) and the mask of least penalty. test/ui.py's qr group holds every module to a reference
 * encoder's for the same version and mask choice. */
#include <stdlib.h>
#include <string.h>

#include "q2ui.h"

/* level M's error correction codewords a block and blocks, versions 1 to 10 */
static const unsigned char ECC[11] = { 0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26 };
static const unsigned char BLOCKS[11] = { 0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5 };

static struct {
    int size;
    unsigned char m[QR_MAX][QR_MAX], fn[QR_MAX][QR_MAX]; /* the modules (1 dark); 1 where a pattern is */
} q;

static int raw_modules(int v) { /* the modules left for codewords once the patterns are placed */
    int n = (16 * v + 128) * v + 64;
    if (v >= 2) {
        int a = v / 7 + 2;
        n -= (25 * a - 10) * a - 55;
        if (v >= 7) n -= 36;
    }
    return n;
}
static int data_codewords(int v) { return raw_modules(v) / 8 - ECC[v] * BLOCKS[v]; }

static void set_fn(int x, int y, int dark) { q.m[y][x] = (unsigned char)dark, q.fn[y][x] = 1; }

/* GF(256) over x^8 + x^4 + x^3 + x^2 + 1 */
static unsigned gf_mul(unsigned x, unsigned y) {
    unsigned z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11d);
        z ^= ((y >> i) & 1) * x;
    }
    return z & 0xff;
}
/* a block's Reed-Solomon remainder of deg codewords */
static void rs_remainder(const unsigned char *data, int n, int deg, unsigned char *out) {
    unsigned char div[30] = { 0 };
    div[deg - 1] = 1;
    for (unsigned root = 1, i = 0; (int)i < deg; ++i, root = gf_mul(root, 2)) {
        for (int j = 0; j < deg; ++j) {
            div[j] = (unsigned char)gf_mul(div[j], root);
            if (j + 1 < deg) div[j] ^= div[j + 1];
        }
    }
    memset(out, 0, (size_t)deg);
    for (int i = 0; i < n; ++i) {
        unsigned f = data[i] ^ out[0];
        memmove(out, out + 1, (size_t)deg - 1), out[deg - 1] = 0;
        for (int j = 0; j < deg; ++j) out[j] ^= (unsigned char)gf_mul(div[j], f);
    }
}

static void format_bits(int mask) { /* level M (00) and the mask, with its BCH code, both copies */
    int data = mask, rem = data;
    for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412, s = q.size;
#define BIT(i) ((bits >> (i)) & 1)
    for (int i = 0; i <= 5; ++i) set_fn(8, i, BIT(i));
    set_fn(8, 7, BIT(6)), set_fn(8, 8, BIT(7)), set_fn(7, 8, BIT(8));
    for (int i = 9; i < 15; ++i) set_fn(14 - i, 8, BIT(i));
    for (int i = 0; i < 8; ++i) set_fn(s - 1 - i, 8, BIT(i));
    for (int i = 8; i < 15; ++i) set_fn(8, s - 15 + i, BIT(i));
#undef BIT
    set_fn(8, s - 8, 1);
}
static void patterns(int v) {
    int s = q.size;
    for (int i = 0; i < s; ++i) set_fn(6, i, i % 2 == 0), set_fn(i, 6, i % 2 == 0);
    const int fx[3] = { 3, s - 4, 3 }, fy[3] = { 3, 3, s - 4 };
    for (int k = 0; k < 3; ++k)
        for (int dy = -4; dy <= 4; ++dy)
            for (int dx = -4; dx <= 4; ++dx) {
                int d = abs(dx) > abs(dy) ? abs(dx) : abs(dy), x = fx[k] + dx, y = fy[k] + dy;
                if (x >= 0 && x < s && y >= 0 && y < s) set_fn(x, y, d != 2 && d != 4);
            }
    if (v >= 2) {
        int n = v / 7 + 2, step = (v * 4 + n * 2 + 1) / (n * 2 - 2) * 2, at[7];
        at[0] = 6;
        for (int i = n - 1, pos = s - 7; i >= 1; --i, pos -= step) at[i] = pos;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                if ((!i && !j) || (!i && j == n - 1) || (i == n - 1 && !j)) continue; /* the finders' corners */
                for (int dy = -2; dy <= 2; ++dy)
                    for (int dx = -2; dx <= 2; ++dx)
                        set_fn(at[i] + dx, at[j] + dy, (abs(dx) > abs(dy) ? abs(dx) : abs(dy)) != 1);
            }
    }
    format_bits(0); /* reserved now, written once the mask is chosen */
    if (v >= 7) {
        int rem = v;
        for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1f25);
        long bits = (long)v << 12 | rem;
        for (int i = 0; i < 18; ++i) {
            int b = (int)((bits >> i) & 1), a = s - 11 + i % 3, c = i / 3;
            set_fn(a, c, b), set_fn(c, a, b);
        }
    }
}
static void codewords(const unsigned char *cw, int n) { /* in the zigzag, two columns at a time from the right */
    int s = q.size, i = 0;
    for (int right = s - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < s; ++vert)
            for (int j = 0; j < 2; ++j) {
                int x = right - j, up = ((right + 1) & 2) == 0, y = up ? s - 1 - vert : vert;
                if (!q.fn[y][x] && i < n * 8) q.m[y][x] = (cw[i >> 3] >> (7 - (i & 7))) & 1, ++i;
            }
    }
}
static void apply_mask(int k) {
    for (int y = 0; y < q.size; ++y)
        for (int x = 0; x < q.size; ++x) {
            int inv;
            switch (k) {
            case 0: inv = (x + y) % 2 == 0; break;
            case 1: inv = y % 2 == 0; break;
            case 2: inv = x % 3 == 0; break;
            case 3: inv = (x + y) % 3 == 0; break;
            case 4: inv = (x / 3 + y / 2) % 2 == 0; break;
            case 5: inv = x * y % 2 + x * y % 3 == 0; break;
            case 6: inv = (x * y % 2 + x * y % 3) % 2 == 0; break;
            default: inv = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
            }
            if (!q.fn[y][x]) q.m[y][x] ^= (unsigned char)inv;
        }
}

/* the penalty's finder-like runs: a run's length added to the last seven */
static void run_add(int len, int *h) {
    if (!h[0]) len += q.size; /* the light border before the first run */
    memmove(h + 1, h, 6 * sizeof *h), h[0] = len;
}
static int run_finders(const int *h) {
    int n = h[1], core = n > 0 && h[2] == n && h[3] == n * 3 && h[4] == n && h[5] == n;
    return (core && h[0] >= n * 4 && h[6] >= n) + (core && h[6] >= n * 4 && h[0] >= n);
}
static long penalty(void) {
    int s = q.size;
    long p = 0;
    for (int pass = 0; pass < 2; ++pass) /* rows, then columns */
        for (int a = 0; a < s; ++a) {
            int colour = 0, run = 0, h[7] = { 0 };
            for (int b = 0; b < s; ++b) {
                int m = pass ? q.m[b][a] : q.m[a][b];
                if (m == colour) {
                    if (++run == 5) p += 3;
                    else if (run > 5) ++p;
                } else {
                    run_add(run, h);
                    if (!colour) p += run_finders(h) * 40;
                    colour = m, run = 1;
                }
            }
            if (colour) run_add(run, h), run = 0;
            run_add(run + s, h);
            p += run_finders(h) * 40;
        }
    int dark = 0;
    for (int y = 0; y < s; ++y)
        for (int x = 0; x < s; ++x) {
            dark += q.m[y][x];
            if (y < s - 1 && x < s - 1 && q.m[y][x] == q.m[y][x + 1] && q.m[y][x] == q.m[y + 1][x] &&
                q.m[y][x] == q.m[y + 1][x + 1])
                p += 3;
        }
    int total = s * s;
    p += (long)((abs(dark * 20 - total * 10) + total - 1) / total - 1) * 10;
    return p;
}

int qr_encode(const char *text, unsigned char out[QR_MAX][QR_MAX]) {
    size_t len = strlen(text);
    int v = 1;
    while (v <= 10 && 4 + (v < 10 ? 8 : 16) + 8 * (long)len > data_codewords(v) * 8) ++v;
    if (v > 10) return 0;
    unsigned char data[300] = { 0 }, all[400];
    int nd = data_codewords(v), bit = 0;
#define PUT(val, nbits)                                                                                                \
    for (int i_ = (nbits) - 1; i_ >= 0; --i_, ++bit) data[bit >> 3] |= (unsigned char)((((val) >> i_) & 1) << (7 - (bit & 7)))
    PUT(4, 4);
    PUT((int)len, v < 10 ? 8 : 16);
    for (size_t i = 0; i < len; ++i) PUT((unsigned char)text[i], 8);
    int term = nd * 8 - bit < 4 ? nd * 8 - bit : 4;
    PUT(0, term);
    bit = (bit + 7) / 8 * 8;
#undef PUT
    for (int i = bit / 8, pad = 0xec; i < nd; ++i, pad ^= 0xec ^ 0x11) data[i] = (unsigned char)pad;
    /* the blocks, the short ones first, their data and then their remainders interleaved */
    int nb = BLOCKS[v], e = ECC[v], raw = raw_modules(v) / 8, nshort = nb - raw % nb, slen = raw / nb, n = 0;
    unsigned char blk[5][160];
    for (int b = 0, at = 0; b < nb; ++b) {
        int dl = slen - e + (b < nshort ? 0 : 1);
        memcpy(blk[b], data + at, (size_t)dl);
        rs_remainder(data + at, dl, e, blk[b] + slen + 1 - e);
        if (b < nshort) blk[b][dl] = 0; /* a short block's gap, skipped below */
        at += dl;
    }
    for (int i = 0; i <= slen; ++i)
        for (int b = 0; b < nb; ++b)
            if (i != slen - e || b >= nshort) all[n++] = blk[b][i];
    memset(&q, 0, sizeof q);
    q.size = v * 4 + 17;
    patterns(v);
    codewords(all, n);
    int best = 0;
    long least = -1;
    for (int k = 0; k < 8; ++k) {
        apply_mask(k), format_bits(k);
        long p = penalty();
        if (least < 0 || p < least) least = p, best = k;
        apply_mask(k);
    }
    apply_mask(best), format_bits(best);
    memcpy(out, q.m, sizeof q.m);
    return q.size;
}
