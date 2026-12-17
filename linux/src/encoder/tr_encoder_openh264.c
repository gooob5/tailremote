#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * Software H.264 fallback encoder (Cisco OpenH264, BSD-2-Clause).
 *
 * Used when neither NVENC nor VA-API is available: VMs, cloud desktops, GPUs
 * without encode blocks, or missing VA drivers. libopenh264 is loaded with
 * dlopen() so the host still starts (hardware-only) without it; the Ubuntu
 * package lists it as Recommends.
 *
 * Produces Constrained Baseline Annex-B, which every H.264 decoder that
 * negotiated High or Main profile can decode (subset). HEVC has no software
 * fallback, matching the Windows host.
 */

#include "tr_encoder.h"
#include "encoder/tr_sw_convert.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifndef TAILREMOTE_OPENH264_SONAME
#define TAILREMOTE_OPENH264_SONAME "libopenh264.so.7"
#endif

#ifdef TAILREMOTE_HAS_OPENH264
#include <wels/codec_api.h>
#include <wels/codec_ver.h>

typedef int (*pfn_create)(ISVCEncoder **);
typedef void (*pfn_destroy)(ISVCEncoder *);
typedef OpenH264Version (*pfn_version)(void);

static struct {
    pthread_once_t once;
    void *so;
    pfn_create create;
    pfn_destroy destroy;
    bool ok;
} g_lib = { PTHREAD_ONCE_INIT, NULL, NULL, NULL, false };

static void load_lib(void) {
    const char *names[] = { TAILREMOTE_OPENH264_SONAME, "libopenh264.so", NULL };
    for (int i = 0; names[i] && !g_lib.so; i++) {
        g_lib.so = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    }
    if (!g_lib.so) return;
    g_lib.create = (pfn_create)dlsym(g_lib.so, "WelsCreateSVCEncoder");
    g_lib.destroy = (pfn_destroy)dlsym(g_lib.so, "WelsDestroySVCEncoder");
    pfn_version ver = (pfn_version)dlsym(g_lib.so, "WelsGetCodecVersion");
    if (!g_lib.create || !g_lib.destroy || !ver) return;
    OpenH264Version v = ver();
    /* Struct layouts in codec_api.h change across minor releases (soname bumps):
     * refuse a library that does not match the headers we compiled against. */
    if (v.uMajor != OPENH264_MAJOR || v.uMinor != OPENH264_MINOR) {
        fprintf(stderr, "[openh264] library %u.%u does not match build headers %d.%d; disabled\n",
                v.uMajor, v.uMinor, OPENH264_MAJOR, OPENH264_MINOR);
        return;
    }
    g_lib.ok = true;
}

bool tr_openh264_available(void) {
    pthread_once(&g_lib.once, load_lib);
    return g_lib.ok;
}

typedef struct {
    ISVCEncoder *enc;
    tr_packet_cb on_pkt;
    void *userdata;
    uint32_t width, height, fps, bitrate;
    uint8_t *i420;
    size_t i420_size;
    uint8_t *out;
    size_t out_cap;
    uint64_t frame_no;
    bool idr_pending; /* requested keyframe not yet emitted (frame was skipped) */
} oh_ctx_t;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int thread_count(uint32_t w, uint32_t h) {
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    int t = (w * h >= 1920u * 1080u) ? 4 : 2;
    if (ncpu > 0 && t > ncpu) t = (int)ncpu;
    return t < 1 ? 1 : t;
}

void *tr_openh264_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata) {
    if (!cfg || !on_pkt || cfg->codec != TR_CODEC_H264) return NULL;
    if (!tr_openh264_available()) return NULL;
    uint32_t w = cfg->width & ~1u, h = cfg->height & ~1u;
    if (w < 16 || h < 16 || w > 4096 || h > 4096) return NULL;

    oh_ctx_t *c = (oh_ctx_t *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    if (g_lib.create(&c->enc) != 0 || !c->enc) {
        free(c);
        return NULL;
    }
    c->on_pkt = on_pkt;
    c->userdata = userdata;
    c->width = w;
    c->height = h;
    c->fps = cfg->fps ? cfg->fps : 60;
    c->bitrate = cfg->bitrate_bps ? cfg->bitrate_bps : 8000000u;

    SEncParamExt p;
    memset(&p, 0, sizeof(p));
    (*c->enc)->GetDefaultParams(c->enc, &p);
    int threads = thread_count(w, h);
    p.iUsageType = SCREEN_CONTENT_REAL_TIME;
    p.iPicWidth = (int)w;
    p.iPicHeight = (int)h;
    p.iTargetBitrate = (int)c->bitrate;
    /* No hard ceiling: TailRTC's BWE drives the target through
     * set_bitrate(), and OpenH264 rejects target changes that cross a
     * configured max (in either order of updates). */
    p.iMaxBitrate = UNSPECIFIED_BIT_RATE;
    p.iRCMode = RC_BITRATE_MODE;
    p.fMaxFrameRate = (float)c->fps;
    p.iTemporalLayerNum = 1;
    p.iSpatialLayerNum = 1;
    p.bEnableFrameSkip = true;     /* drop instead of blowing the bitrate */
    p.uiIntraPeriod = 0;           /* IDR only on request (PLI / keyframe) */
    p.eSpsPpsIdStrategy = CONSTANT_ID;
    p.bPrefixNalAddingCtrl = false;
    p.bEnableDenoise = false;
    p.bEnableBackgroundDetection = false; /* unsupported for screen content */
    p.bEnableAdaptiveQuant = false;
    p.bEnableLongTermReference = false;
    p.bEnableSceneChangeDetect = true;
    p.iComplexityMode = LOW_COMPLEXITY;
    p.iMultipleThreadIdc = (unsigned short)threads;
    p.iEntropyCodingModeFlag = 0;  /* CAVLC: Constrained Baseline */
    p.sSpatialLayers[0].iVideoWidth = (int)w;
    p.sSpatialLayers[0].iVideoHeight = (int)h;
    p.sSpatialLayers[0].fFrameRate = (float)c->fps;
    p.sSpatialLayers[0].iSpatialBitrate = (int)c->bitrate;
    p.sSpatialLayers[0].iMaxSpatialBitrate = UNSPECIFIED_BIT_RATE;
    p.sSpatialLayers[0].uiProfileIdc = PRO_BASELINE;
    p.sSpatialLayers[0].uiLevelIdc = LEVEL_UNKNOWN; /* let the encoder derive it */
    p.sSpatialLayers[0].sSliceArgument.uiSliceMode = threads > 1 ? SM_FIXEDSLCNUM_SLICE : SM_SINGLE_SLICE;
    p.sSpatialLayers[0].sSliceArgument.uiSliceNum = (unsigned)(threads > 1 ? threads : 1);

    if ((*c->enc)->InitializeExt(c->enc, &p) != 0) {
        fprintf(stderr, "[openh264] InitializeExt %ux%u@%u failed\n", w, h, c->fps);
        g_lib.destroy(c->enc);
        free(c);
        return NULL;
    }
    int fmt = videoFormatI420;
    (*c->enc)->SetOption(c->enc, ENCODER_OPTION_DATAFORMAT, &fmt);

    c->i420_size = (size_t)w * h * 3 / 2;
    c->i420 = (uint8_t *)malloc(c->i420_size);
    if (!c->i420) {
        (*c->enc)->Uninitialize(c->enc);
        g_lib.destroy(c->enc);
        free(c);
        return NULL;
    }
    fprintf(stderr, "[openh264] software H.264 %ux%u@%u %u kbps threads=%d\n",
            w, h, c->fps, c->bitrate / 1000, threads);
    return c;
}

int tr_openh264_encode(void *ctx, const tr_frame_t *frame, bool force_idr) {
    oh_ctx_t *c = (oh_ctx_t *)ctx;
    if (!c || !frame || frame->width == 0 || frame->height == 0) return -1;

    const uint8_t *src = frame->shm_data;
    void *map = NULL;
    size_t map_len = 0;
    if (frame->is_dmabuf) {
        /* Linear dmabufs can be read directly; tiled ones cannot (caller then
         * disables dmabuf capture and retries with SHM). */
        if (frame->dmabuf_fd < 0 || frame->drm_modifier != 0) return -1;
        map_len = (size_t)frame->stride * frame->height;
        map = mmap(NULL, map_len, PROT_READ, MAP_SHARED, frame->dmabuf_fd, 0);
        if (map == MAP_FAILED) return -1;
        src = (const uint8_t *)map;
    }
    if (!src) return -1;

    double t0 = now_ms();
    uint8_t *yp = c->i420;
    uint8_t *up = yp + (size_t)c->width * c->height;
    uint8_t *vp = up + (size_t)(c->width / 2) * (c->height / 2);
    int rc = tr_sw_bgrx_to_i420(src, frame->width, frame->height, frame->stride, frame->y_invert,
                                yp, c->width, up, c->width / 2, vp, c->width / 2,
                                c->width, c->height);
    if (map) munmap(map, map_len);
    if (rc != 0) return -1;

    /* A requested IDR must survive rate-control skips, or a viewer waiting
     * for a keyframe (PLI after loss / new session) would stall. */
    if (force_idr) c->idr_pending = true;
    if (c->idr_pending) (*c->enc)->ForceIntraFrame(c->enc, true);

    SSourcePicture pic;
    memset(&pic, 0, sizeof(pic));
    pic.iColorFormat = videoFormatI420;
    pic.iPicWidth = (int)c->width;
    pic.iPicHeight = (int)c->height;
    pic.iStride[0] = (int)c->width;
    pic.iStride[1] = pic.iStride[2] = (int)(c->width / 2);
    pic.pData[0] = yp;
    pic.pData[1] = up;
    pic.pData[2] = vp;
    pic.uiTimeStamp = (long long)(frame->pts_us / 1000);

    SFrameBSInfo info;
    memset(&info, 0, sizeof(info));
    if ((*c->enc)->EncodeFrame(c->enc, &pic, &info) != cmResultSuccess) return -1;
    c->frame_no++;
    if (info.eFrameType == videoFrameTypeSkip || info.eFrameType == videoFrameTypeInvalid) {
        return 0; /* rate control dropped it */
    }

    size_t total = 0;
    for (int l = 0; l < info.iLayerNum; l++) {
        const SLayerBSInfo *li = &info.sLayerInfo[l];
        for (int n = 0; n < li->iNalCount; n++) total += (size_t)li->pNalLengthInByte[n];
    }
    if (total == 0) return 0;
    if (total > c->out_cap) {
        uint8_t *nb = (uint8_t *)realloc(c->out, total);
        if (!nb) return -1;
        c->out = nb;
        c->out_cap = total;
    }
    size_t off = 0;
    for (int l = 0; l < info.iLayerNum; l++) {
        const SLayerBSInfo *li = &info.sLayerInfo[l];
        size_t ll = 0;
        for (int n = 0; n < li->iNalCount; n++) ll += (size_t)li->pNalLengthInByte[n];
        memcpy(c->out + off, li->pBsBuf, ll);
        off += ll;
    }

    tr_encoded_pkt_t pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.data = c->out;
    pkt.size = off;
    pkt.pts_us = frame->pts_us;
    pkt.is_keyframe = info.eFrameType == videoFrameTypeIDR || info.eFrameType == videoFrameTypeI;
    if (info.eFrameType == videoFrameTypeIDR) c->idr_pending = false;
    pkt.encode_ms = now_ms() - t0;
    c->on_pkt(&pkt, c->userdata);
    return 0;
}

int tr_openh264_set_bitrate(void *ctx, uint32_t bitrate_bps) {
    oh_ctx_t *c = (oh_ctx_t *)ctx;
    if (!c || bitrate_bps == 0) return -1;
    if (bitrate_bps == c->bitrate) return 0;
    SBitrateInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.iBitrate = (int)bitrate_bps;
    bi.iLayer = SPATIAL_LAYER_ALL;
    int rc = (*c->enc)->SetOption(c->enc, ENCODER_OPTION_BITRATE, &bi);
    if (rc == 0) c->bitrate = bitrate_bps;
    return rc == 0 ? 0 : -1;
}

const char *tr_openh264_backend_name(const void *ctx) {
    (void)ctx;
    return "openh264_h264_software";
}

void tr_openh264_destroy(void *ctx) {
    oh_ctx_t *c = (oh_ctx_t *)ctx;
    if (!c) return;
    if (c->enc) {
        (*c->enc)->Uninitialize(c->enc);
        g_lib.destroy(c->enc);
    }
    free(c->i420);
    free(c->out);
    free(c);
}

bool tr_openh264_supports_hevc(void) { return false; }

#else /* !TAILREMOTE_HAS_OPENH264 */

bool tr_openh264_available(void) { return false; }
void *tr_openh264_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *ud) {
    (void)cfg; (void)on_pkt; (void)ud;
    return NULL;
}
int tr_openh264_encode(void *ctx, const tr_frame_t *f, bool idr) { (void)ctx; (void)f; (void)idr; return -1; }
int tr_openh264_set_bitrate(void *ctx, uint32_t b) { (void)ctx; (void)b; return -1; }
const char *tr_openh264_backend_name(const void *ctx) { (void)ctx; return "none"; }
void tr_openh264_destroy(void *ctx) { (void)ctx; }
bool tr_openh264_supports_hevc(void) { return false; }

#endif
