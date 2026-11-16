/* Nayuki's QR Code generator (patch/qrcodegen/, MIT, docs/third-party.md#qr-code-generator), unchanged,
 * compiled here: peq.h first, so its libc calls go through demo's imports (peq_lib_*); demo imports
 * no abs(), labs() or strchr(), so its uses of them are the compiler's or qr_strchr; and NDEBUG drops
 * its asserts, as demo imports no __assert_fail. tailscale.c's sign-in code calls
 * qrcodegen_encodeBinary. */
#define NDEBUG
#include "peq.h"
static const char *qr_strchr(const char *s, int c) {
    for (; *s; ++s)
        if (*s == (char)c) return s;
    return c ? 0 : s;
}
#define abs(x) __builtin_abs(x)
#define labs(x) __builtin_labs(x)
#define strchr(s, c) qr_strchr(s, c)
#include "qrcodegen/qrcodegen.c"
