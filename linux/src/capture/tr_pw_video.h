#pragma once

/*
 * PipeWire screen-cast video consumer.
 *
 * Connects to a PipeWire video node produced by a compositor screen cast
 * (Mutter's org.gnome.Mutter.ScreenCast or xdg-desktop-portal ScreenCast) and
 * delivers frames as tr_frame_t (SHM BGRx/BGRA, i.e. DRM XRGB8888/ARGB8888).
 *
 * The consumer keeps a private copy of the latest frame so that a "settle"
 * request (or a keyframe request on a static desktop) can re-emit it, matching
 * the wlr-screencopy backend's semantics.
 */

#include "tr_capture.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct tr_pw_video tr_pw_video_t;

typedef struct {
    uint32_t node_id;      /* PipeWire node to consume */
    int      pw_fd;        /* portal remote fd (>= 0, ownership transferred), or -1 for default daemon */
    int      target_fps;   /* max framerate requested */
    int constant_rate; /* repeat the last picture while nothing changes (game streaming) */
    int      fixed_width;  /* > 0: offer only this size (drives Mutter virtual monitor size) */
    int      fixed_height;
} tr_pw_video_cfg_t;

tr_pw_video_t *tr_pw_video_create(const tr_pw_video_cfg_t *cfg);

/* Swap the frame sink. Pass NULL to detach. Thread-safe. */
void tr_pw_video_set_sink(tr_pw_video_t *v, tr_frame_cb cb, void *userdata);

/* Pass on only this part of the stream (w 0: all of it); may change at any time. */
void tr_pw_video_set_crop(tr_pw_video_t *v, int x, int y, int w, int h);

/* Re-emit the last frame (flagged is_settle) to the current sink, if any. */
void tr_pw_video_request_settle(tr_pw_video_t *v);

/* True once the stream reached PW_STREAM_STATE_ERROR or was disconnected. */
bool tr_pw_video_failed(tr_pw_video_t *v);

/* Last negotiated size (0 if not yet negotiated). */
void tr_pw_video_get_size(tr_pw_video_t *v, int *w, int *h);

/* Number of frames delivered so far (diagnostics / tests). */
uint64_t tr_pw_video_frame_count(tr_pw_video_t *v);

void tr_pw_video_destroy(tr_pw_video_t *v);

/* Pure helpers exposed for unit tests. */
uint32_t tr_pw_video_drm_format_for_spa(uint32_t spa_video_format);
