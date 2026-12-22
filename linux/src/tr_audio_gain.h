#ifndef TR_AUDIO_GAIN_H
#define TR_AUDIO_GAIN_H

#include <math.h>
#include <stddef.h>

/* Loudness for the viewer with a peak limiter, one encoder frame at a time: a boosted
 * loud passage is turned down smoothly instead of being cut off (which sounds harsh).
 * `level` keeps the gain in use between calls; start it at 0. */
#define TR_GAIN_CEILING 0.94f

static inline void tr_audio_apply_gain(float *pcm, size_t frames, size_t channels, float want, float *level) {
    float peak = 0.0f;
    for (size_t i = 0; i < frames * channels; ++i) {
        const float a = fabsf(pcm[i]);
        if (a > peak) peak = a;
    }
    const float from = *level > 0.0f ? *level : want;
    /* Up again by at most ~0.4 dB a frame, so the level doesn't pump. */
    float to = from < want ? fminf(want, from * 1.05f) : want;
    if (want > 1.0f && peak * to > TR_GAIN_CEILING) to = fmaxf(1.0f, TR_GAIN_CEILING / peak);
    /* Down quickly, up over the whole frame. */
    const size_t ramp = to < from ? frames / 16 + 1 : frames;
    for (size_t f = 0; f < frames; ++f) {
        const float t = f < ramp ? (float)(f + 1) / (float)ramp : 1.0f;
        const float g = from + (to - from) * t;
        for (size_t c = 0; c < channels; ++c) {
            const float v = pcm[f * channels + c] * g;
            pcm[f * channels + c] = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
        }
    }
    *level = to;
}

#endif
