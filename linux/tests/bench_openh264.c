/*
 * Software encode path benchmark (not a pass/fail test): BGRx->I420
 * conversion plus OpenH264 encode through the host's encoder module, on
 * synthetic moving desktop-like content, at common sizes. Reports median
 * and p95 per-frame times and output bitrate. Run: bench_openh264 [frames]
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tr_encoder.h"
#include "encoder/tr_sw_convert.h"

bool tr_openh264_available(void);
void *tr_openh264_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
int tr_openh264_encode(void *ctx, const tr_frame_t *frame, bool force_idr);
void tr_openh264_destroy(void *ctx);

static size_t g_bytes;
static double g_enc_ms[2000];
static int g_n;
static void on_pkt(const tr_encoded_pkt_t *p, void *ud) {
    (void)ud;
    g_bytes += p->size;
    if (g_n < 2000) g_enc_ms[g_n++] = p->encode_ms;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static int cmpd(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static void draw(uint8_t *p, int w, int h, int f) {
    for (int y = 0; y < h; y++) {
        uint32_t *row = (uint32_t *)(p + (size_t)y * w * 4);
        for (int x = 0; x < w; x++) row[x] = 0xff10202a;
    }
    for (int i = 0; i < 12; i++) { /* moving bars */
        int bx = (f * 8 + i * w / 12) % w, by = i * h / 12, bw = w / 10, bh = h / 14;
        uint32_t c = 0xff000000u | (uint32_t)((i * 37 % 255) << 16 | (i * 91 % 255) << 8 | (i * 53 % 255));
        for (int y = by; y < by + bh && y < h; y++)
            for (int x = bx; x < bx + bw && x < w; x++) ((uint32_t *)(p + (size_t)y * w * 4))[x] = c;
    }
    for (int y = 0; y < h; y += 37) /* text-like high-frequency rows */
        for (int x = (f * 3) % 7; x < w; x += 7) ((uint32_t *)(p + (size_t)y * w * 4))[x] = 0xffffffff;
}

static void run(int w, int h, int fps, uint32_t bps, int frames) {
    tr_encoder_cfg_t cfg = { .codec = TR_CODEC_H264, .width = (uint32_t)w, .height = (uint32_t)h,
                             .fps = (uint32_t)fps, .bitrate_bps = bps, .h264_profile_idc = 66 };
    g_bytes = 0;
    g_n = 0;
    void *enc = tr_openh264_create(&cfg, on_pkt, NULL);
    if (!enc) { printf("%dx%d: encoder create failed\n", w, h); return; }
    uint8_t *bgrx = malloc((size_t)w * h * 4);
    uint8_t *yp = malloc((size_t)w * h), *up = malloc((size_t)w * h / 4), *vp = malloc((size_t)w * h / 4);
    double *conv = calloc((size_t)frames, sizeof(double)), *total = calloc((size_t)frames, sizeof(double));
    for (int f = 0; f < frames; f++) {
        draw(bgrx, w, h, f);
        double t0 = now_ms();
        tr_sw_bgrx_to_i420(bgrx, w, h, w * 4, 0, yp, w, up, w / 2, vp, w / 2, w, h);
        conv[f] = now_ms() - t0;
        tr_frame_t fr = { .width = (uint32_t)w, .height = (uint32_t)h, .stride = (uint32_t)w * 4,
                          .drm_format = 0x34325258, .dmabuf_fd = -1, .shm_data = bgrx,
                          .shm_size = (size_t)w * h * 4, .pts_us = (int64_t)f * 1000000 / fps };
        double t1 = now_ms();
        tr_openh264_encode(enc, &fr, f == 0);
        total[f] = now_ms() - t1;
    }
    qsort(conv, (size_t)frames, sizeof(double), cmpd);
    qsort(total, (size_t)frames, sizeof(double), cmpd);
    qsort(g_enc_ms, (size_t)g_n, sizeof(double), cmpd);
    /* Frames rate control skipped cost almost nothing; report the encode
     * time of emitted frames (measured inside the encoder) separately. */
    double ep50 = g_n ? g_enc_ms[g_n / 2] : 0, ep95 = g_n ? g_enc_ms[g_n * 95 / 100] : 0;
    printf("%4dx%-4d @%d fps %4.1f Mbps: BGRx->I420 p50 %.2f ms | encode (emitted) p50 %.2f p95 %.2f ms"
           " | all-frames p50 %.2f ms | emitted %d/%d | output %.1f Mbps\n",
           w, h, fps, bps / 1e6, conv[frames / 2], ep50, ep95, total[frames / 2], g_n, frames,
           g_bytes * 8.0 / ((double)frames / fps) / 1e6);
    tr_openh264_destroy(enc);
    free(bgrx); free(yp); free(up); free(vp); free(conv); free(total);
}

int main(int argc, char **argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 300;
    if (frames < 20) frames = 20;
    if (!tr_openh264_available()) { printf("OpenH264 not available\n"); return 77; }
    run(1280, 720, 60, 8000000, frames);
    run(1920, 1080, 60, 12000000, frames);
    run(1920, 1080, 30, 8000000, frames);
    run(2560, 1440, 30, 12000000, frames);
    return 0;
}
