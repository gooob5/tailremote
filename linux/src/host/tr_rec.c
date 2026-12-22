#include "host/tr_rec.h"

#include "host/tr_steam.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define QUEUE_MAX (48u << 20) /* a disk that stalls loses recording, never the stream */

enum { F_VIDEO, F_VIDEO_IDX, F_AUDIO, F_AUDIO_IDX, F_INPUT, F_EVENTS, F_VIEWER, F_COUNT };
static const char *const FILES[F_COUNT] = {"video.ts",  "video.idx",    "audio.ogg",   "audio.idx",
                                           "input.bin", "events.jsonl", "viewer.jsonl"};

typedef struct block {
    struct block *next;
    int file; /* -1: the end */
    size_t len;
    uint8_t data[];
} block_t;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
/* One per recording, with its own queue: the next one may start while the last one finishes writing. */
typedef struct {
    char dir[600];
    pthread_cond_t cv;
    block_t *head, *tail; /* guarded by g_mu */
    size_t queued;
} writer_t;
static writer_t *g_writer;
static const void *g_owner;
static char g_dir[600];
static unsigned g_lost;
static uint64_t g_t0;
static tr_rec_ts_t g_ts;
static uint32_t g_ogg_seq;
static uint64_t g_ogg_pos;
static uint32_t g_w, g_h;

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* ---- transport stream ---- */

static uint32_t crc_mpeg(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= (uint32_t)*p++ << 24;
        for (int i = 0; i < 8; i++) c = (c << 1) ^ ((c >> 31) ? 0x04c11db7u : 0);
    }
    return c;
}

static void ts_table(uint8_t *pkt, unsigned pid, uint8_t *cc, const uint8_t *sec, size_t n) {
    memset(pkt, 0xff, 188);
    pkt[0] = 0x47;
    pkt[1] = (uint8_t)(0x40 | pid >> 8);
    pkt[2] = (uint8_t)pid;
    pkt[3] = (uint8_t)(0x10 | ((*cc)++ & 15));
    pkt[4] = 0;
    memcpy(pkt + 5, sec, n);
    uint32_t c = crc_mpeg(sec, n);
    for (int i = 0; i < 4; i++) pkt[5 + n + (size_t)i] = (uint8_t)(c >> (24 - 8 * i));
}

size_t tr_rec_ts_size(size_t len) { return 188 * (2 + (len + 14 + 8) / 184 + 2); }

size_t tr_rec_ts_frame(tr_rec_ts_t *ts, uint8_t *out, size_t cap, const uint8_t *data, size_t len, uint64_t pts90,
                       bool key, bool hevc) {
    if (cap < tr_rec_ts_size(len)) return 0;
    uint8_t *o = out;
    if (key) {
        const uint8_t pat[] = {0x00, 0xb0, 0x0d, 0, 1, 0xc1, 0, 0, 0, 1, 0xf0, 0x00};
        const uint8_t pmt[] = {0x02, 0xb0, 0x12, 0, 1, 0xc1, 0, 0, 0xe1, 0x00, 0xf0, 0, hevc ? 0x24 : 0x1b, 0xe1, 0x00, 0xf0, 0};
        ts_table(o, 0, &ts->cc[0], pat, sizeof(pat));
        ts_table(o + 188, 0x1000, &ts->cc[1], pmt, sizeof(pmt));
        o += 376;
    }
    pts90 &= 0x1ffffffffULL;
    const uint8_t pes[14] = {0, 0, 1, 0xe0, 0, 0, 0x80, 0x80, 5, (uint8_t)(0x21 | (pts90 >> 29 & 0x0e)),
                             (uint8_t)(pts90 >> 22), (uint8_t)(1 | (pts90 >> 14 & 0xfe)), (uint8_t)(pts90 >> 7),
                             (uint8_t)(1 | (pts90 << 1 & 0xfe))};
    size_t total = sizeof(pes) + len, at = 0;
    while (at < total) {
        const bool first = at == 0;
        size_t left = total - at;
        size_t af = first ? 8 : 0; /* adaptation field, its length byte included */
        if (left < 184 - af) af = 184 - left;
        size_t n = 184 - af;
        o[0] = 0x47;
        o[1] = (uint8_t)((first ? 0x40 : 0) | 0x01);
        o[2] = 0x00;
        o[3] = (uint8_t)((af ? 0x30 : 0x10) | (ts->cc[2]++ & 15));
        uint8_t *p = o + 4;
        if (af) {
            p[0] = (uint8_t)(af - 1);
            if (af > 1) {
                memset(p + 1, 0xff, af - 1);
                p[1] = (uint8_t)(first ? 0x10 | (key ? 0x40 : 0) : 0);
            }
            if (first) { /* the clock, a little ahead of the picture */
                p[2] = (uint8_t)(pts90 >> 25);
                p[3] = (uint8_t)(pts90 >> 17);
                p[4] = (uint8_t)(pts90 >> 9);
                p[5] = (uint8_t)(pts90 >> 1);
                p[6] = (uint8_t)((pts90 & 1) << 7 | 0x7e);
                p[7] = 0;
            }
            p += af;
        }
        for (size_t k = 0; k < n;) {
            const size_t pos = at + k;
            const size_t m = pos < sizeof(pes) ? (sizeof(pes) - pos < n - k ? sizeof(pes) - pos : n - k) : n - k;
            memcpy(p + k, pos < sizeof(pes) ? pes + pos : data + (pos - sizeof(pes)), m);
            k += m;
        }
        at += n;
        o += 188;
    }
    return (size_t)(o - out);
}

/* ---- Ogg Opus ---- */

static size_t ogg_page(uint8_t *o, uint8_t flags, uint64_t granule, const uint8_t *data, size_t len) {
    size_t segs = len / 255 + 1;
    memcpy(o, "OggS\0", 5);
    o[5] = flags;
    for (int i = 0; i < 8; i++) o[6 + i] = (uint8_t)(granule >> (8 * i));
    memcpy(o + 14, "TREC", 4);
    for (int i = 0; i < 4; i++) o[18 + i] = (uint8_t)(g_ogg_seq >> (8 * i));
    g_ogg_seq++;
    memset(o + 22, 0, 4);
    o[26] = (uint8_t)segs;
    memset(o + 27, 255, segs - 1);
    o[27 + segs - 1] = (uint8_t)(len % 255);
    memcpy(o + 27 + segs, data, len);
    const size_t n = 27 + segs + len;
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint32_t)o[i] << 24;
        for (int b = 0; b < 8; b++) c = (c << 1) ^ ((c >> 31) ? 0x04c11db7u : 0);
    }
    for (int i = 0; i < 4; i++) o[22 + i] = (uint8_t)(c >> (8 * i));
    return n;
}

/* Samples at 48 kHz in one Opus packet (RFC 6716, table 2). */
static unsigned opus_samples(const uint8_t *d, size_t len) {
    const unsigned cfg = d[0] >> 3, code = d[0] & 3;
    static const unsigned silk[] = {480, 960, 1920, 2880}, celt[] = {120, 240, 480, 960};
    const unsigned one = cfg < 12 ? silk[cfg & 3] : cfg < 16 ? 480u << (cfg & 1) : celt[cfg & 3];
    return one * (code == 0 ? 1 : code < 3 ? 2 : len > 1 ? (d[1] & 63u) : 1);
}

/* ---- queue and writer ---- */

static bool put_locked(int file, const void *data, size_t len) {
    writer_t *w = g_writer;
    if (!w) return false;
    if (file >= 0 && w->queued + len > QUEUE_MAX) {
        g_lost++;
        return false;
    }
    block_t *b = (block_t *)malloc(sizeof(*b) + len);
    if (!b) return false;
    b->next = NULL;
    b->file = file;
    b->len = len;
    if (len) memcpy(b->data, data, len);
    if (w->tail) w->tail->next = b;
    else w->head = b;
    w->tail = b;
    w->queued += len;
    pthread_cond_signal(&w->cv);
    return true;
}

static void *writer_thread(void *arg) {
    writer_t *w = (writer_t *)arg;
    FILE *f[F_COUNT] = {0};
    char p[700];
    for (int i = 0; i < F_COUNT; i++) {
        snprintf(p, sizeof(p), "%s/%s", w->dir, FILES[i]);
        f[i] = fopen(p, "we");
    }
    time_t flushed = time(NULL);
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!w->head) pthread_cond_wait(&w->cv, &g_mu);
        block_t *b = w->head;
        w->head = b->next;
        if (!w->head) w->tail = NULL;
        w->queued -= b->len;
        pthread_mutex_unlock(&g_mu);
        const int file = b->file;
        if (file >= 0 && f[file]) (void)fwrite(b->data, 1, b->len, f[file]);
        free(b);
        if (file < 0) break;
        if (time(NULL) - flushed >= 2) {
            flushed = time(NULL);
            for (int i = 0; i < F_COUNT; i++) if (f[i]) fflush(f[i]);
        }
    }
    for (int i = 0; i < F_COUNT; i++) if (f[i]) fclose(f[i]);
    snprintf(p, sizeof(p), "%s/closed", w->dir);
    FILE *c = fopen(p, "we");
    if (c) fclose(c);
    pthread_cond_destroy(&w->cv);
    free(w);
    return NULL;
}

static void event_locked(const char *src, const char *members) {
    char line[2300];
    int n = snprintf(line, sizeof(line), "{\"t\":%llu,\"src\":\"%s\",%s}\n", (unsigned long long)now_us(), src, members);
    if (n > 0 && (size_t)n < sizeof(line)) (void)put_locked(F_EVENTS, line, (size_t)n);
}

/* ---- switch ---- */

static bool config_path(char *out, size_t cap, const char *name) {
    const char *home = getenv("HOME");
    return home && snprintf(out, cap, "%s/.config/tailremote/%s", home, name) < (int)cap;
}

bool tr_rec_enabled(void) {
    char p[600];
    return config_path(p, sizeof(p), "rec-off") && access(p, F_OK) != 0;
}

bool tr_rec_set_enabled(bool on) {
    char p[600];
    if (config_path(p, sizeof(p), "rec-off")) {
        if (on) {
            (void)remove(p);
        } else {
            FILE *f = fopen(p, "we");
            if (f) fclose(f);
        }
    }
    return tr_rec_enabled();
}

bool tr_rec_dir(char *out, size_t cap) {
    pthread_mutex_lock(&g_mu);
    const bool on = g_owner != NULL;
    if (on) snprintf(out, cap, "%s", g_dir);
    pthread_mutex_unlock(&g_mu);
    return on;
}

void tr_rec_start(const void *owner, const char *kind) {
    const char *home = getenv("HOME");
    char helper[600];
    if (!owner || !home || !tr_rec_enabled()) return;
    if (!config_path(helper, sizeof(helper), "trrec.py") || access(helper, R_OK) != 0) return;
    writer_t *w = (writer_t *)calloc(1, sizeof(*w));
    if (!w) return;
    pthread_cond_init(&w->cv, NULL);
    pthread_mutex_lock(&g_mu);
    if (g_owner) { /* one at a time: the first viewer's */
        pthread_mutex_unlock(&g_mu);
        free(w);
        return;
    }
    const uint64_t t = now_us();
    const time_t s = (time_t)(t / 1000000u);
    struct tm tm;
    char stamp[32];
    localtime_r(&s, &tm);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
    snprintf(g_dir, sizeof(g_dir), "%s/.local/share/tailremote/rec", home);
    for (char *p = g_dir + strlen(home) + 1; ; p++) {
        if (*p && *p != '/') continue;
        const char c = *p;
        *p = 0;
        (void)mkdir(g_dir, 0700);
        *p = c;
        if (!c) break;
    }
    const size_t n = strlen(g_dir);
    snprintf(g_dir + n, sizeof(g_dir) - n, "/%s", stamp);
    pthread_t th;
    snprintf(w->dir, sizeof(w->dir), "%s", g_dir);
    if (mkdir(g_dir, 0700) != 0 || pthread_create(&th, NULL, writer_thread, w) != 0) {
        pthread_mutex_unlock(&g_mu);
        fprintf(stderr, "[tailremote] rec: can't record to %s: %s\n", w->dir, strerror(errno));
        free(w);
        return;
    }
    pthread_detach(th);
    g_writer = w;
    g_owner = owner;
    g_t0 = t;
    g_lost = 0;
    g_w = g_h = 0;
    memset(&g_ts, 0, sizeof(g_ts));
    g_ogg_seq = 0;
    g_ogg_pos = 0;
    uint8_t page[128];
    const uint8_t head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0, 0, 0x80, 0xbb, 0, 0, 0, 0, 0};
    const uint8_t tags[26] = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's', 10, 0, 0, 0, 't', 'a', 'i', 'l', 'r', 'e', 'm', 'o', 't', 'e'};
    size_t k = ogg_page(page, 2, 0, head, sizeof(head));
    (void)put_locked(F_AUDIO, page, k);
    k = ogg_page(page, 0, 0, tags, sizeof(tags));
    (void)put_locked(F_AUDIO, page, k);
    char m[80];
    snprintf(m, sizeof(m), "\"type\":\"start\",\"kind\":\"%s\"", kind);
    event_locked("host", m);
    char dir[600];
    snprintf(dir, sizeof(dir), "%s", g_dir);
    pthread_mutex_unlock(&g_mu);
    const char *argv[] = {"/usr/bin/python3", helper, "live", dir, NULL};
    (void)tr_steam_spawn(argv);
    fprintf(stderr, "[tailremote] rec: recording to %s\n", dir);
}

void tr_rec_stop(const void *owner, const char *why) {
    pthread_mutex_lock(&g_mu);
    if (owner && g_owner == owner) {
        char m[160];
        snprintf(m, sizeof(m), "\"type\":\"stop\",\"why\":\"%s\",\"lost_blocks\":%u", why, g_lost);
        event_locked("host", m);
        if (put_locked(-1, NULL, 0)) g_writer = NULL; /* the thread frees it */
        g_owner = NULL;
    }
    pthread_mutex_unlock(&g_mu);
}

/* ---- taps ---- */

void tr_rec_video(const void *owner, const uint8_t *data, size_t len, bool key, bool hevc, uint32_t w, uint32_t h,
                  double encode_ms, bool repeat) {
    pthread_mutex_lock(&g_mu);
    if (g_owner && g_owner == owner) {
        const uint64_t t = now_us();
        const size_t cap = tr_rec_ts_size(len);
        uint8_t *buf = (uint8_t *)malloc(cap);
        if (buf) {
            const size_t n = tr_rec_ts_frame(&g_ts, buf, cap, data, len, (t - g_t0) * 9 / 100, key, hevc);
            char line[120];
            const bool kept = n && put_locked(F_VIDEO, buf, n);
            const int m = snprintf(line, sizeof(line), "%llu,%zu,%d,%u,%u,%.2f,%d,%d\n", (unsigned long long)t, len, key, w, h,
                                   encode_ms, kept, repeat);
            (void)put_locked(F_VIDEO_IDX, line, (size_t)m);
            free(buf);
        }
        if (w != g_w || h != g_h) {
            char ev[80];
            g_w = w;
            g_h = h;
            snprintf(ev, sizeof(ev), "\"type\":\"stream-size\",\"w\":%u,\"h\":%u", w, h);
            event_locked("host", ev);
        }
    }
    pthread_mutex_unlock(&g_mu);
}

void tr_rec_audio(const void *owner, const uint8_t *data, size_t len) {
    uint8_t page[27 + 8 + 1500];
    if (!len || len > 1500) return;
    pthread_mutex_lock(&g_mu);
    if (g_owner && g_owner == owner) {
        g_ogg_pos += opus_samples(data, len);
        const size_t n = ogg_page(page, 0, g_ogg_pos, data, len);
        char line[64];
        (void)put_locked(F_AUDIO, page, n);
        const int m = snprintf(line, sizeof(line), "%llu,%zu\n", (unsigned long long)now_us(), len);
        (void)put_locked(F_AUDIO_IDX, line, (size_t)m);
    }
    pthread_mutex_unlock(&g_mu);
}

void tr_rec_pad(const void *owner, const uint8_t report[64]) {
    uint8_t rec[72];
    pthread_mutex_lock(&g_mu);
    if (g_owner && g_owner == owner) {
        const uint64_t t = now_us();
        for (int i = 0; i < 8; i++) rec[i] = (uint8_t)(t >> (8 * i));
        memcpy(rec + 8, report, 64);
        (void)put_locked(F_INPUT, rec, sizeof(rec));
    }
    pthread_mutex_unlock(&g_mu);
}

void tr_rec_event(const void *owner, const char *src, const char *fmt, ...) {
    char m[2048];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    if (n <= 0 || (size_t)n >= sizeof(m)) return;
    pthread_mutex_lock(&g_mu);
    if (g_owner && (!owner || g_owner == owner)) event_locked(src, m);
    pthread_mutex_unlock(&g_mu);
}

void tr_rec_viewer(const void *owner, const char *json, size_t len) {
    if (!len || len > 65536 || memchr(json, '\n', len)) return;
    pthread_mutex_lock(&g_mu);
    if (g_owner && g_owner == owner) {
        char head[48];
        const int n = snprintf(head, sizeof(head), "%llu ", (unsigned long long)now_us());
        uint8_t *b = (uint8_t *)malloc((size_t)n + len + 1);
        if (b) {
            memcpy(b, head, (size_t)n);
            memcpy(b + n, json, len);
            b[(size_t)n + len] = '\n';
            (void)put_locked(F_VIEWER, b, (size_t)n + len + 1);
            free(b);
        }
    }
    pthread_mutex_unlock(&g_mu);
}

const char *tr_rec_key_name(const char *code) {
    static const char *const plain[] = {"Enter", "Escape", "Tab", "Backspace", "ArrowUp", "ArrowDown", "ArrowLeft",
                                        "ArrowRight", "ShiftLeft", "ShiftRight", "ControlLeft", "ControlRight",
                                        "AltLeft", "AltRight", "MetaLeft", "MetaRight", "PageUp", "PageDown", "Home",
                                        "End", "Delete", "Insert", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8",
                                        "F9", "F10", "F11", "F12"};
    for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++)
        if (strcmp(code, plain[i]) == 0) return plain[i];
    return "(character)";
}
