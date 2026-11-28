/* q2player --decode URL: one file or stream decoded to 48 kHz 16-bit stereo on stdout, for q2tuner, whose receiver
 * plays a station's stream as its programme (docs/tuner.md#the-stream). The opening and decoding are the player's own
 * (source.c, stream.c: FFmpeg's http, https through mbedTLS checked against the player's CA bundle), with no cache, so
 * a live stream starts at once and its bytes are read on this thread alone; libswresample makes any rate and channel
 * count 48 kHz stereo. A stream's ICY StreamTitle, each time it changes, is a line on stderr: `StreamTitle: TEXT`.
 * Stdout is a pipe the reader paces; this ends with 0 at the stream's end, 1 when it does not open or fails. */
#include "q2player.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>

static int put(const uint8_t *p, size_t n) {
    while (n) {
        ssize_t r = write(1, p, n);
        if (r <= 0) return -1;
        p += r, n -= (size_t)r;
    }
    return 0;
}

static void title(struct source *s, char *last, size_t room) {
    char t[512];
    if (!stream_icy_title(source_stream(s), t, sizeof t) || !strcmp(t, last)) return;
    snprintf(last, room, "%s", t);
    fprintf(stderr, "StreamTitle: %s\n", t);
}

int decode_main(const char *url) {
    static struct song song;
    snprintf(song.url, sizeof song.url, "%s", url);
    song.cache_kb = 0, song.hw = 17;
    int error = 0;
    struct source *s = source_open(&song, &error, NULL);
    if (!s) return fprintf(stderr, "q2player: --decode: %s did not open (%d)\n", url, error), 1;
    const struct pcm_format *f = source_format(s);
    if (f->dsd) return fprintf(stderr, "q2player: --decode: DSD is not decoded to PCM\n"), source_close(s), 1;
    enum AVSampleFormat in = f->is_float ? AV_SAMPLE_FMT_FLT : f->bytes == 2 ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_S32;
    AVChannelLayout from, to = AV_CHANNEL_LAYOUT_STEREO;
    av_channel_layout_default(&from, f->channels);
    SwrContext *swr = NULL;
    if (swr_alloc_set_opts2(&swr, &to, AV_SAMPLE_FMT_S16, 48000, &from, in, f->rate, 0, NULL) < 0 || swr_init(swr) < 0)
        return fprintf(stderr, "q2player: --decode: no resampler\n"), source_close(s), 1;
    uint8_t *out = NULL;
    int cap = 0, failed = 0;
    char last[512] = "";
    for (;;) {
        const uint8_t *data;
        int n = source_read(s, &data);
        title(s, last, sizeof last);
        if (n < 0) failed = 1;
        if (n <= 0) break;
        int room = swr_get_out_samples(swr, n);
        if (room > cap && !(out = realloc(out, (size_t)(cap = room) * 4))) return 1;
        int got = swr_convert(swr, &out, room, &data, n);
        if (got < 0 || put(out, (size_t)got * 4)) {
            failed = 1;
            break;
        }
    }
    int got = failed ? 0 : swr_convert(swr, &out, cap, NULL, 0); /* what the resampler holds back */
    if (got > 0) put(out, (size_t)got * 4);
    swr_free(&swr);
    free(out);
    source_close(s);
    return failed;
}
