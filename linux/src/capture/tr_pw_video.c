#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_pw_video.h"
#include "tr_pace.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TR_DRM_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define TR_DRM_FORMAT_XRGB8888 TR_DRM_FOURCC('X', 'R', '2', '4')
#define TR_DRM_FORMAT_ARGB8888 TR_DRM_FOURCC('A', 'R', '2', '4')

#ifdef TAILREMOTE_HAS_PIPEWIRE
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/props.h>
#include <spa/debug/types.h>
#include <spa/utils/result.h>
#endif

uint32_t tr_pw_video_drm_format_for_spa(uint32_t spa_video_format) {
#ifdef TAILREMOTE_HAS_PIPEWIRE
    switch (spa_video_format) {
    case SPA_VIDEO_FORMAT_BGRx: return TR_DRM_FORMAT_XRGB8888;
    case SPA_VIDEO_FORMAT_BGRA: return TR_DRM_FORMAT_ARGB8888;
    default: return 0;
    }
#else
    (void)spa_video_format;
    return 0;
#endif
}

#ifndef TAILREMOTE_HAS_PIPEWIRE

tr_pw_video_t *tr_pw_video_create(const tr_pw_video_cfg_t *cfg) { (void)cfg; return NULL; }
void tr_pw_video_set_sink(tr_pw_video_t *v, tr_frame_cb cb, void *ud) { (void)v; (void)cb; (void)ud; }
void tr_pw_video_request_settle(tr_pw_video_t *v) { (void)v; }
bool tr_pw_video_failed(tr_pw_video_t *v) { (void)v; return true; }
void tr_pw_video_get_size(tr_pw_video_t *v, int *w, int *h) { (void)v; if (w) *w = 0; if (h) *h = 0; }
uint64_t tr_pw_video_frame_count(tr_pw_video_t *v) { (void)v; return 0; }
void tr_pw_video_destroy(tr_pw_video_t *v) { (void)v; }

#else

typedef struct {
    uint8_t *data;
    size_t   cap;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t drm_format;
    int64_t  pts_us;
    bool     valid;
} frame_slot_t;

struct tr_pw_video {
    tr_pw_video_cfg_t cfg;

    struct pw_thread_loop *loop;
    struct pw_context     *context;
    struct pw_core        *core;
    struct spa_hook        core_listener;
    struct pw_stream      *stream;
    struct spa_hook        stream_listener;

    struct spa_video_info_raw fmt;
    bool                      fmt_valid;
    uint32_t                  drm_format;
    atomic_int                neg_w;
    atomic_int                neg_h;
    atomic_bool               failed;
    atomic_uint_fast64_t      frames;

    /* Mailbox between PipeWire thread (producer) and worker (consumer). */
    pthread_mutex_t mb_mu;
    pthread_cond_t  mb_cv;
    frame_slot_t    pending;   /* written by PW thread */
    frame_slot_t    current;   /* owned by worker */
    bool            has_new;
    bool            settle_req;
    bool            stop;
    pthread_t       worker;
    bool            worker_started;

    int             cut_x, cut_y, cut_w, cut_h; /* guarded by mb_mu: tr_pw_video_set_crop */

    /* Sink, guarded so detach waits for an in-flight callback. */
    pthread_mutex_t sink_mu;
    tr_frame_cb     sink;
    void           *sink_ud;
};

static pthread_once_t g_pw_once = PTHREAD_ONCE_INIT;
static void pw_init_once(void) { pw_init(NULL, NULL); }

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

static bool slot_reserve(frame_slot_t *s, size_t need) {
    if (s->cap >= need) return true;
    uint8_t *p = (uint8_t *)realloc(s->data, need);
    if (!p) return false;
    s->data = p;
    s->cap  = need;
    return true;
}

static void deliver(tr_pw_video_t *v, const frame_slot_t *s, bool settle, bool repeat) {
    pthread_mutex_lock(&v->sink_mu);
    if (v->sink && s->valid) {
        tr_frame_t f;
        memset(&f, 0, sizeof(f));
        f.width      = s->width;
        f.height     = s->height;
        f.stride     = s->stride;
        f.drm_format = s->drm_format;
        f.dmabuf_fd  = -1;
        f.shm_data   = s->data;
        f.shm_size   = (size_t)s->stride * s->height;
        f.pts_us     = settle || repeat ? mono_us() : s->pts_us;
        f.is_dmabuf  = false;
        f.is_settle  = settle;
        f.is_repeat  = repeat;
        f.y_invert   = false;
        v->sink(&f, v->sink_ud);
    }
    pthread_mutex_unlock(&v->sink_mu);
}

static void *worker_main(void *arg) {
    tr_pw_video_t *v = (tr_pw_video_t *)arg;
    tr_pace_t pace;
    tr_pace_init(&pace, v->cfg.target_fps);
    pthread_mutex_lock(&v->mb_mu);
    for (;;) {
        bool repeat = false;
        while (!v->stop && !v->has_new && !v->settle_req && !repeat) {
            if (v->cfg.constant_rate && pace.interval > 0 && v->current.valid) {
                /* A still picture keeps the stream's frame rate, as Remote Play does. */
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                int64_t left = tr_pace_repeat(&pace, mono_us());
                ts.tv_nsec += (long)left * 1000L;
                ts.tv_sec  += ts.tv_nsec / 1000000000L;
                ts.tv_nsec %= 1000000000L;
                repeat = pthread_cond_timedwait(&v->mb_cv, &v->mb_mu, &ts) == ETIMEDOUT && !v->has_new && !v->settle_req;
            } else {
                pthread_cond_wait(&v->mb_cv, &v->mb_mu);
            }
        }
        if (v->stop) break;
        bool settle = false;
        if (v->has_new) {
            int64_t now = mono_us();
            int64_t wait_us = tr_pace_wait(&pace, now);
            if (wait_us > 0) {
                /* Too early: wait, newest frame wins. */
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += (long)(wait_us % 1000000) * 1000L;
                ts.tv_sec  += (time_t)(wait_us / 1000000) + ts.tv_nsec / 1000000000L;
                ts.tv_nsec %= 1000000000L;
                pthread_cond_timedwait(&v->mb_cv, &v->mb_mu, &ts);
                if (v->stop) break;
                continue;
            }
            frame_slot_t tmp = v->current;
            v->current = v->pending;
            v->pending = tmp;
            v->pending.valid = false;
            v->has_new = false;
            tr_pace_sent(&pace, now, false);
        } else if (repeat) {
            tr_pace_sent(&pace, mono_us(), true);
        } else {
            settle = true;
        }
        v->settle_req = false;
        pthread_mutex_unlock(&v->mb_mu);
        deliver(v, &v->current, settle, repeat);
        pthread_mutex_lock(&v->mb_mu);
    }
    pthread_mutex_unlock(&v->mb_mu);
    return NULL;
}

static void on_process(void *userdata) {
    tr_pw_video_t *v = (tr_pw_video_t *)userdata;
    struct pw_buffer *b = NULL, *next;
    /* Drain to the newest buffer: latency over completeness. */
    while ((next = pw_stream_dequeue_buffer(v->stream)) != NULL) {
        if (b) pw_stream_queue_buffer(v->stream, b);
        b = next;
    }
    if (!b) return;

    struct spa_buffer *buf = b->buffer;
    if (!v->fmt_valid || !v->drm_format || buf->n_datas < 1) goto done;

    struct spa_meta_header *h = spa_buffer_find_meta_data(buf, SPA_META_Header, sizeof(*h));
    if (h && (h->flags & SPA_META_HEADER_FLAG_CORRUPTED)) goto done;

    struct spa_data *d = &buf->datas[0];
    if (!d->data || !d->chunk) goto done;
    if (d->chunk->size == 0) goto done; /* cursor-only / no new content */
    if (d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) goto done;

    uint32_t w = v->fmt.size.width, hgt = v->fmt.size.height;
    int32_t stride = d->chunk->stride;
    if (stride <= 0) stride = (int32_t)(w * 4);
    if (w == 0 || hgt == 0 || (uint32_t)stride < w * 4) goto done;
    size_t need = (size_t)stride * hgt;
    if ((size_t)d->chunk->offset + need > d->maxsize) goto done;

    /* A window stream: the window is a region of the buffer. */
    size_t skip = 0;
    struct spa_meta_region *crop = spa_buffer_find_meta_data(buf, SPA_META_VideoCrop, sizeof(*crop));
    if (crop && spa_meta_region_is_valid(crop) && crop->region.position.x >= 0 && crop->region.position.y >= 0 &&
        crop->region.size.width >= 16 && crop->region.size.height >= 16 &&
        (uint32_t)crop->region.position.x + crop->region.size.width <= w &&
        (uint32_t)crop->region.position.y + crop->region.size.height <= hgt) {
        skip = (size_t)crop->region.position.y * (size_t)stride + (size_t)crop->region.position.x * 4;
        w = crop->region.size.width & ~1u;
        hgt = crop->region.size.height & ~1u;
        need = (size_t)stride * (hgt - 1) + (size_t)w * 4;
        atomic_store(&v->neg_w, (int)w);
        atomic_store(&v->neg_h, (int)hgt);
    }

    pthread_mutex_lock(&v->mb_mu);
    if (v->cut_w > 0) {
        if ((uint32_t)(v->cut_x + v->cut_w) > w || (uint32_t)(v->cut_y + v->cut_h) > hgt) {
            pthread_mutex_unlock(&v->mb_mu);
            goto done; /* the screen's mode changed under the window */
        }
        skip += (size_t)v->cut_y * (size_t)stride + (size_t)v->cut_x * 4;
        w = (uint32_t)v->cut_w & ~1u;
        hgt = (uint32_t)v->cut_h & ~1u;
        atomic_store(&v->neg_w, (int)w);
        atomic_store(&v->neg_h, (int)hgt);
        /* Something else on the screen changed: not a new picture. */
        const uint8_t *src = (const uint8_t *)d->data + d->chunk->offset + skip;
        const frame_slot_t *last = v->has_new ? &v->pending : &v->current;
        if (last->valid && last->width == w && last->height == hgt && last->stride == w * 4) {
            uint32_t y = 0;
            while (y < hgt && memcmp(last->data + (size_t)y * w * 4, src + (size_t)y * (size_t)stride, w * 4) == 0) y++;
            if (y == hgt) {
                pthread_mutex_unlock(&v->mb_mu);
                goto done;
            }
        }
        if (slot_reserve(&v->pending, (size_t)w * 4 * hgt)) {
            for (uint32_t y = 0; y < hgt; y++) memcpy(v->pending.data + (size_t)y * w * 4, src + (size_t)y * (size_t)stride, w * 4);
            stride = (int32_t)(w * 4);
        } else {
            pthread_mutex_unlock(&v->mb_mu);
            goto done;
        }
    } else if (slot_reserve(&v->pending, (size_t)stride * hgt)) {
        memcpy(v->pending.data, (const uint8_t *)d->data + d->chunk->offset + skip, need);
    } else {
        pthread_mutex_unlock(&v->mb_mu);
        goto done;
    }
    {
        v->pending.width      = w;
        v->pending.height     = hgt;
        v->pending.stride     = (uint32_t)stride;
        v->pending.drm_format = v->drm_format;
        v->pending.pts_us     = mono_us();
        v->pending.valid      = true;
        v->has_new            = true;
        atomic_fetch_add(&v->frames, 1);
        pthread_cond_signal(&v->mb_cv);
    }
    pthread_mutex_unlock(&v->mb_mu);

done:
    pw_stream_queue_buffer(v->stream, b);
}

static void on_param_changed(void *userdata, uint32_t id, const struct spa_pod *param) {
    tr_pw_video_t *v = (tr_pw_video_t *)userdata;
    if (!param || id != SPA_PARAM_Format) return;

    uint32_t media_type, media_subtype;
    if (spa_format_parse(param, &media_type, &media_subtype) < 0) return;
    if (media_type != SPA_MEDIA_TYPE_video || media_subtype != SPA_MEDIA_SUBTYPE_raw) return;
    if (spa_format_video_raw_parse(param, &v->fmt) < 0) return;

    v->drm_format = tr_pw_video_drm_format_for_spa(v->fmt.format);
    v->fmt_valid  = v->drm_format != 0;
    atomic_store(&v->neg_w, (int)v->fmt.size.width);
    atomic_store(&v->neg_h, (int)v->fmt.size.height);
    if (!v->fmt_valid) {
        fprintf(stderr, "[tailremote] pw_video: unsupported format %u\n", v->fmt.format);
        return;
    }

    uint8_t pbuf[1024];
    struct spa_pod_builder bld = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    const struct spa_pod *params[3];
    uint32_t stride = v->fmt.size.width * 4;
    params[0] = spa_pod_builder_add_object(&bld,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
        SPA_PARAM_BUFFERS_blocks,  SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size,    SPA_POD_Int((int32_t)(stride * v->fmt.size.height)),
        SPA_PARAM_BUFFERS_stride,  SPA_POD_Int((int32_t)stride),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
    params[1] = spa_pod_builder_add_object(&bld,
        SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_header)));
    params[2] = spa_pod_builder_add_object(&bld,
        SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop),
        SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_region)));
    pw_stream_update_params(v->stream, params, 3);
}

static void on_state_changed(void *userdata, enum pw_stream_state old,
                             enum pw_stream_state state, const char *error) {
    tr_pw_video_t *v = (tr_pw_video_t *)userdata;
    (void)old;
    if (state == PW_STREAM_STATE_ERROR) {
        fprintf(stderr, "[tailremote] pw_video: stream error: %s\n", error ? error : "?");
        atomic_store(&v->failed, true);
    } else if (state == PW_STREAM_STATE_UNCONNECTED) {
        atomic_store(&v->failed, true);
    }
}

static const struct pw_stream_events k_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state_changed,
    .param_changed = on_param_changed,
    .process       = on_process,
};

static void on_core_error(void *userdata, uint32_t id, int seq, int res, const char *message) {
    tr_pw_video_t *v = (tr_pw_video_t *)userdata;
    (void)seq;
    if (id == PW_ID_CORE) {
        fprintf(stderr, "[tailremote] pw_video: core error %d: %s\n", res, message ? message : "?");
        if (res == -EPIPE) atomic_store(&v->failed, true);
    }
}

static const struct pw_core_events k_core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
};

static void teardown(tr_pw_video_t *v) {
    if (v->loop) {
        pw_thread_loop_lock(v->loop);
        if (v->stream) {
            spa_hook_remove(&v->stream_listener);
            pw_stream_disconnect(v->stream);
            pw_stream_destroy(v->stream);
            v->stream = NULL;
        }
        if (v->core) {
            spa_hook_remove(&v->core_listener);
            pw_core_disconnect(v->core);
            v->core = NULL;
        }
        pw_thread_loop_unlock(v->loop);
        pw_thread_loop_stop(v->loop);
        if (v->context) {
            pw_context_destroy(v->context);
            v->context = NULL;
        }
        pw_thread_loop_destroy(v->loop);
        v->loop = NULL;
    }
}

tr_pw_video_t *tr_pw_video_create(const tr_pw_video_cfg_t *cfg) {
    if (!cfg) return NULL;
    pthread_once(&g_pw_once, pw_init_once);

    tr_pw_video_t *v = (tr_pw_video_t *)calloc(1, sizeof(*v));
    if (!v) {
        if (cfg->pw_fd >= 0) close(cfg->pw_fd);
        return NULL;
    }
    v->cfg = *cfg;
    pthread_mutex_init(&v->mb_mu, NULL);
    pthread_cond_init(&v->mb_cv, NULL);
    pthread_mutex_init(&v->sink_mu, NULL);
    atomic_init(&v->failed, false);
    atomic_init(&v->frames, 0);
    atomic_init(&v->neg_w, 0);
    atomic_init(&v->neg_h, 0);

    if (pthread_create(&v->worker, NULL, worker_main, v) != 0) {
        if (cfg->pw_fd >= 0) close(cfg->pw_fd);
        goto fail;
    }
    v->worker_started = true;

    v->loop = pw_thread_loop_new("tailremote-video", NULL);
    if (!v->loop) {
        if (cfg->pw_fd >= 0) close(cfg->pw_fd);
        goto fail;
    }
    v->context = pw_context_new(pw_thread_loop_get_loop(v->loop), NULL, 0);
    if (!v->context) {
        if (cfg->pw_fd >= 0) close(cfg->pw_fd);
        goto fail;
    }
    if (pw_thread_loop_start(v->loop) < 0) {
        if (cfg->pw_fd >= 0) close(cfg->pw_fd);
        goto fail;
    }

    pw_thread_loop_lock(v->loop);
    if (cfg->pw_fd >= 0) {
        v->core = pw_context_connect_fd(v->context, cfg->pw_fd, NULL, 0); /* takes fd ownership */
    } else {
        v->core = pw_context_connect(v->context, NULL, 0);
    }
    if (!v->core) {
        pw_thread_loop_unlock(v->loop);
        fprintf(stderr, "[tailremote] pw_video: cannot connect to PipeWire\n");
        goto fail;
    }
    pw_core_add_listener(v->core, &v->core_listener, &k_core_events, v);

    v->stream = pw_stream_new(v->core, "tailremote-screen",
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
                          PW_KEY_MEDIA_CATEGORY, "Capture",
                          PW_KEY_MEDIA_ROLE, "Screen",
                          NULL));
    if (!v->stream) {
        pw_thread_loop_unlock(v->loop);
        goto fail;
    }
    pw_stream_add_listener(v->stream, &v->stream_listener, &k_stream_events, v);

    uint8_t pbuf[1024];
    struct spa_pod_builder bld = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    int fps = cfg->target_fps > 0 ? cfg->target_fps : 60;
    /* Mutter holds a picture back to the screen's next refresh when it comes a little under 1/fps after the
     * last one, so a 60 fps game on a faster screen would lose a quarter of them. The worker keeps the rate. */
    if (cfg->constant_rate) fps *= 2;
    struct spa_rectangle def_size = SPA_RECTANGLE(1920, 1080);
    struct spa_rectangle min_size = SPA_RECTANGLE(1, 1);
    struct spa_rectangle max_size = SPA_RECTANGLE(8192, 8192);
    if (cfg->fixed_width > 0 && cfg->fixed_height > 0) {
        def_size = min_size = max_size =
            SPA_RECTANGLE((uint32_t)cfg->fixed_width, (uint32_t)cfg->fixed_height);
    }
    struct spa_fraction zero = SPA_FRACTION(0, 1);
    struct spa_fraction maxfr = SPA_FRACTION((uint32_t)fps, 1);
    struct spa_fraction minfr = SPA_FRACTION(1, 1);
    const struct spa_pod *params[1];
    params[0] = spa_pod_builder_add_object(&bld,
        SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType,    SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3,
            SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA),
        SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&zero),
        SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&maxfr, &minfr, &maxfr));

    int rc = pw_stream_connect(v->stream, PW_DIRECTION_INPUT, cfg->node_id,
                               (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT |
                                                      PW_STREAM_FLAG_MAP_BUFFERS),
                               params, 1);
    pw_thread_loop_unlock(v->loop);
    if (rc < 0) {
        fprintf(stderr, "[tailremote] pw_video: connect node %u failed: %s\n",
                cfg->node_id, spa_strerror(rc));
        goto fail;
    }
    return v;

fail:
    tr_pw_video_destroy(v);
    return NULL;
}

void tr_pw_video_set_sink(tr_pw_video_t *v, tr_frame_cb cb, void *userdata) {
    if (!v) return;
    pthread_mutex_lock(&v->sink_mu);
    v->sink    = cb;
    v->sink_ud = userdata;
    pthread_mutex_unlock(&v->sink_mu);
}

void tr_pw_video_set_crop(tr_pw_video_t *v, int x, int y, int w, int h) {
    if (!v) return;
    pthread_mutex_lock(&v->mb_mu);
    v->cut_x = x;
    v->cut_y = y;
    v->cut_w = w;
    v->cut_h = h;
    pthread_mutex_unlock(&v->mb_mu);
}

void tr_pw_video_request_settle(tr_pw_video_t *v) {
    if (!v) return;
    pthread_mutex_lock(&v->mb_mu);
    v->settle_req = true;
    pthread_cond_signal(&v->mb_cv);
    pthread_mutex_unlock(&v->mb_mu);
}

bool tr_pw_video_failed(tr_pw_video_t *v) {
    return !v || atomic_load(&v->failed);
}

void tr_pw_video_get_size(tr_pw_video_t *v, int *w, int *h) {
    if (w) *w = v ? atomic_load(&v->neg_w) : 0;
    if (h) *h = v ? atomic_load(&v->neg_h) : 0;
}

uint64_t tr_pw_video_frame_count(tr_pw_video_t *v) {
    return v ? (uint64_t)atomic_load(&v->frames) : 0;
}

void tr_pw_video_destroy(tr_pw_video_t *v) {
    if (!v) return;
    tr_pw_video_set_sink(v, NULL, NULL);
    teardown(v);
    if (v->worker_started) {
        pthread_mutex_lock(&v->mb_mu);
        v->stop = true;
        pthread_cond_broadcast(&v->mb_cv);
        pthread_mutex_unlock(&v->mb_mu);
        pthread_join(v->worker, NULL);
    }
    free(v->pending.data);
    free(v->current.data);
    pthread_mutex_destroy(&v->sink_mu);
    pthread_cond_destroy(&v->mb_cv);
    pthread_mutex_destroy(&v->mb_mu);
    free(v);
}

#endif /* TAILREMOTE_HAS_PIPEWIRE */
