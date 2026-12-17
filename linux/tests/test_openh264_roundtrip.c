/*
 * OpenH264 software encoder round trip: encode synthetic BGRx screen content
 * with the host's encoder (tr_encoder_openh264.c), decode the Annex-B output
 * with OpenH264's own decoder, and compare against the source.
 *
 * Exit 77 (skip) when libopenh264 cannot be loaded.
 */
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wels/codec_api.h>

#include "tr_encoder.h"
#include "encoder/tr_sw_convert.h"

bool tr_openh264_available(void);
void *tr_openh264_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
int tr_openh264_encode(void *ctx, const tr_frame_t *frame, bool force_idr);
int tr_openh264_set_bitrate(void *ctx, uint32_t bitrate_bps);
const char *tr_openh264_backend_name(const void *ctx);
void tr_openh264_destroy(void *ctx);

static int g_checks, g_fail;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); } } while (0)

#define W 640
#define H 360
#define NFRAMES 30

typedef struct {
    uint8_t *data[NFRAMES + 8];
    size_t size[NFRAMES + 8];
    bool key[NFRAMES + 8];
    int n;
} pkts_t;

static void on_pkt(const tr_encoded_pkt_t *p, void *ud) {
    pkts_t *k = ud;
    if (k->n >= NFRAMES + 8) return;
    k->data[k->n] = malloc(p->size);
    memcpy(k->data[k->n], p->data, p->size);
    k->size[k->n] = p->size;
    k->key[k->n] = p->is_keyframe;
    k->n++;
}

/* Desktop-like content: flat background, a moving window with text-ish stripes. */
static void draw(uint8_t *bgrx, int f) {
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t *p = bgrx + ((size_t)y * W + x) * 4;
            p[0] = 0x30; p[1] = 0x28; p[2] = 0x20; p[3] = 0xff;
            int wx = 40 + f * 6, wy = 60;
            if (x >= wx && x < wx + 300 && y >= wy && y < wy + 200) {
                bool stripe = ((y - wy) / 6) % 3 == 0 && ((x - wx) / 4) % 5 != 0;
                uint8_t v = stripe ? 0x20 : 0xf0;
                p[0] = p[1] = p[2] = v;
            }
            if (y < 24) { p[0] = 0x80; p[1] = 0x40; p[2] = (uint8_t)(x / 3); }
        }
}

static bool nal_has_type(const uint8_t *d, size_t n, int type) {
    for (size_t i = 0; i + 3 < n; i++) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1 && (d[i + 3] & 0x1f) == type) return true;
    }
    return false;
}

static double psnr_y(const uint8_t *a, const uint8_t *b, int stride_b) {
    double se = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            double d = (double)a[y * W + x] - b[y * stride_b + x];
            se += d * d;
        }
    double mse = se / (W * H);
    return mse == 0 ? 99.0 : 10.0 * log10(255.0 * 255.0 / mse);
}

int main(void) {
    if (!tr_openh264_available()) {
        printf("[test_openh264_roundtrip] SKIP: libopenh264 not loadable\n");
        return 77;
    }
    void *so = dlopen(TAILREMOTE_OPENH264_SONAME, RTLD_NOW | RTLD_LOCAL);
    if (!so) so = dlopen("libopenh264.so", RTLD_NOW | RTLD_LOCAL);
    long (*mk_dec)(ISVCDecoder **) = so ? (long (*)(ISVCDecoder **))dlsym(so, "WelsCreateDecoder") : NULL;
    void (*rm_dec)(ISVCDecoder *) = so ? (void (*)(ISVCDecoder *))dlsym(so, "WelsDestroyDecoder") : NULL;
    CHECK(mk_dec && rm_dec);
    if (!mk_dec || !rm_dec) return 1;

    pkts_t pk;
    memset(&pk, 0, sizeof(pk));
    tr_encoder_cfg_t cfg = { .codec = TR_CODEC_H264, .width = W, .height = H, .fps = 30,
                             .bitrate_bps = 4000000, .h264_profile_idc = 100 };
    void *enc = tr_openh264_create(&cfg, on_pkt, &pk);
    CHECK(enc != NULL);
    if (!enc) return 1;
    CHECK(strcmp(tr_openh264_backend_name(enc), "openh264_h264_software") == 0);

    uint8_t *bgrx = malloc((size_t)W * H * 4);
    uint8_t *ref_y[NFRAMES];
    uint8_t *ru = malloc(W * H / 4), *rv = malloc(W * H / 4);
    for (int f = 0; f < NFRAMES; f++) {
        draw(bgrx, f);
        ref_y[f] = malloc((size_t)W * H);
        tr_sw_bgrx_to_i420(bgrx, W, H, W * 4, 0, ref_y[f], W, ru, W / 2, rv, W / 2, W, H);
        tr_frame_t fr = { .width = W, .height = H, .stride = W * 4, .drm_format = 0x34325258,
                          .dmabuf_fd = -1, .shm_data = bgrx, .shm_size = (size_t)W * H * 4,
                          .pts_us = (int64_t)f * 33333 };
        if (f == 10) CHECK(tr_openh264_set_bitrate(enc, 2000000) == 0); /* lower */
        if (f == 15) CHECK(tr_openh264_set_bitrate(enc, 6000000) == 0); /* raise */
        if (f == 16) CHECK(tr_openh264_set_bitrate(enc, 6000000) == 0); /* same */
        if (f == 17) CHECK(tr_openh264_set_bitrate(enc, 0) == -1);
        CHECK(tr_openh264_encode(enc, &fr, f == 0 || f == 20) == 0);
    }

    /* Every input frame produced a packet (frame skipping is allowed by the
     * encoder only under rate pressure, which this bitrate avoids). */
    CHECK(pk.n == NFRAMES);
    CHECK(pk.n > 20 && pk.key[0] && pk.key[20]);
    CHECK(nal_has_type(pk.data[0], pk.size[0], 7) && nal_has_type(pk.data[0], pk.size[0], 8) &&
          nal_has_type(pk.data[0], pk.size[0], 5));
    CHECK(pk.n > 20 && nal_has_type(pk.data[20], pk.size[20], 5));
    CHECK(pk.n > 5 && !pk.key[5] && !nal_has_type(pk.data[5], pk.size[5], 5));
    /* SPS profile_idc: Constrained Baseline (66) with constraint_set1. */
    for (size_t i = 0; i + 5 < pk.size[0]; i++) {
        if (pk.data[0][i] == 0 && pk.data[0][i + 1] == 0 && pk.data[0][i + 2] == 1 && (pk.data[0][i + 3] & 0x1f) == 7) {
            CHECK(pk.data[0][i + 4] == 66);
            CHECK((pk.data[0][i + 5] & 0x40) != 0);
            break;
        }
    }

    ISVCDecoder *dec = NULL;
    CHECK(mk_dec(&dec) == 0 && dec);
    SDecodingParam dp;
    memset(&dp, 0, sizeof(dp));
    dp.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    CHECK((*dec)->Initialize(dec, &dp) == 0);
    int decoded = 0;
    double min_psnr = 99, sum_psnr = 0;
    size_t total_bytes = 0;
    for (int i = 0; i < pk.n; i++) {
        total_bytes += pk.size[i];
        uint8_t *dst[3] = { 0 };
        SBufferInfo bi;
        memset(&bi, 0, sizeof(bi));
        DECODING_STATE st = (*dec)->DecodeFrameNoDelay(dec, pk.data[i], (int)pk.size[i], dst, &bi);
        CHECK(st == dsErrorFree);
        if (bi.iBufferStatus == 1) {
            CHECK(bi.UsrData.sSystemBuffer.iWidth == W && bi.UsrData.sSystemBuffer.iHeight == H);
            double p = psnr_y(ref_y[i], dst[0], bi.UsrData.sSystemBuffer.iStride[0]);
            if (p < min_psnr) min_psnr = p;
            sum_psnr += p;
            decoded++;
        }
    }
    CHECK(decoded == pk.n);
    printf("[test_openh264_roundtrip] %d frames %dx%d, %zu bytes, Y-PSNR min %.1f dB avg %.1f dB\n",
           decoded, W, H, total_bytes, min_psnr, decoded ? sum_psnr / decoded : 0);
    /* Screen content at 2-4 Mbps 640x360 is near-lossless; 30 dB is a loose floor. */
    CHECK(min_psnr > 30.0);

    /* Rate control follows set_bitrate(): noise content at 8 Mbps vs 600 kbps. */
    {
        pkts_t rk;
        memset(&rk, 0, sizeof(rk));
        tr_encoder_cfg_t rc = cfg;
        rc.bitrate_bps = 8000000;
        void *e2 = tr_openh264_create(&rc, on_pkt, &rk);
        CHECK(e2 != NULL);
        uint32_t seed = 12345;
        size_t hi = 0, lo = 0;
        int nhi = 0, nlo = 0;
        for (int f = 0; f < NFRAMES && e2; f++) {
            for (size_t i = 0; i < (size_t)W * H * 4; i++) {
                seed = seed * 1103515245u + 12345u;
                bgrx[i] = (uint8_t)(seed >> 16);
            }
            if (f == 10) CHECK(tr_openh264_set_bitrate(e2, 600000) == 0);
            int before = rk.n;
            tr_frame_t fr = { .width = W, .height = H, .stride = W * 4, .drm_format = 0x34325258,
                              .dmabuf_fd = -1, .shm_data = bgrx, .shm_size = (size_t)W * H * 4,
                              .pts_us = (int64_t)f * 33333 };
            CHECK(tr_openh264_encode(e2, &fr, false) == 0);
            for (int i = before; i < rk.n; i++) {
                if (f >= 2 && f < 10) { hi += rk.size[i]; nhi++; }
                if (f >= 20) { lo += rk.size[i]; nlo++; }
            }
        }
        /* Frame skipping under pressure is allowed: compare bytes per input frame. */
        double bpf_hi = hi / 8.0, bpf_lo = lo / 10.0;
        printf("[test_openh264_roundtrip] rate control: %.0f B/frame at 8 Mbps, %.0f B/frame at 600 kbps (%d/%d pkts)\n",
               bpf_hi, bpf_lo, nhi, nlo);
        CHECK(bpf_lo < bpf_hi * 0.5);

        /* Keyframe requested while rate control skips every frame: the first
         * packet after content becomes encodable must be that IDR. */
        int mark = rk.n;
        for (int f = 0; f < 6; f++) {
            for (size_t i = 0; i < (size_t)W * H * 4; i++) {
                seed = seed * 1103515245u + 12345u;
                bgrx[i] = (uint8_t)(seed >> 16);
            }
            tr_frame_t fr = { .width = W, .height = H, .stride = W * 4, .drm_format = 0x34325258,
                              .dmabuf_fd = -1, .shm_data = bgrx, .shm_size = (size_t)W * H * 4,
                              .pts_us = (int64_t)(NFRAMES + f) * 33333 };
            CHECK(tr_openh264_encode(e2, &fr, f == 0) == 0);
        }
        int skipped_idr = rk.n == mark; /* only meaningful if the request was skipped */
        CHECK(tr_openh264_set_bitrate(e2, 8000000) == 0);
        for (int f = 0; f < 30 && rk.n == mark; f++) {
            draw(bgrx, f);
            tr_frame_t fr = { .width = W, .height = H, .stride = W * 4, .drm_format = 0x34325258,
                              .dmabuf_fd = -1, .shm_data = bgrx, .shm_size = (size_t)W * H * 4,
                              .pts_us = (int64_t)(NFRAMES + 6 + f) * 33333 };
            CHECK(tr_openh264_encode(e2, &fr, false) == 0);
        }
        CHECK(rk.n > mark);
        if (rk.n > mark) {
            CHECK(rk.key[mark] && nal_has_type(rk.data[mark], rk.size[mark], 5));
            printf("[test_openh264_roundtrip] IDR %s skipped frames: first packet keyframe=%d\n",
                   skipped_idr ? "carried across" : "emitted without", rk.key[mark]);
        }
        tr_openh264_destroy(e2);
        for (int i = 0; i < rk.n; i++) free(rk.data[i]);
    }

    (*dec)->Uninitialize(dec);
    rm_dec(dec);
    tr_openh264_destroy(enc);
    for (int i = 0; i < pk.n; i++) free(pk.data[i]);
    for (int f = 0; f < NFRAMES; f++) free(ref_y[f]);
    free(bgrx); free(ru); free(rv);
    if (g_fail) {
        fprintf(stderr, "[test_openh264_roundtrip] FAIL (%d of %d checks)\n", g_fail, g_checks);
        return 1;
    }
    printf("[test_openh264_roundtrip] PASS (%d checks)\n", g_checks);
    return 0;
}
