#pragma once
/*
 * Records a game stream for later diagnosis: exactly what was sent (video, audio), what came
 * back (controller reports, the viewer's own measurements) and what happened, all on one clock.
 * Nothing is encoded again and a thread of its own writes, so the stream never waits for the disk.
 * trrec.py (linux/tools) adds this machine's side while it runs and writes the report after.
 * Desktop streams are never recorded, and typed letters are never written down.
 * Off unless ~/.config/tailremote/rec-on exists (the viewer can switch it).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Everything below does nothing unless owner is the session being recorded. */
void tr_rec_start(const void *owner, const char *kind);
void tr_rec_stop(const void *owner, const char *why);
bool tr_rec_set_enabled(bool on); /* returns the new state */
bool tr_rec_enabled(void);
/* The running recording's directory; false if there is none. */
bool tr_rec_dir(char *out, size_t cap);

void tr_rec_video(const void *owner, const uint8_t *data, size_t len, bool key, bool hevc, uint32_t w, uint32_t h,
                  double encode_ms, bool repeat);
void tr_rec_audio(const void *owner, const uint8_t *data, size_t len);
void tr_rec_pad(const void *owner, const uint8_t report[64]);
/* json: the members of an object, without its braces. owner NULL: whatever is being recorded. */
void tr_rec_event(const void *owner, const char *src, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
/* A line from the viewer (one JSON object). */
void tr_rec_viewer(const void *owner, const char *json, size_t len);
/* A key code safe to write down: letters and digits become "(character)". */
const char *tr_rec_key_name(const char *code);

/* MPEG transport stream writer, exposed for the tests. Returns the bytes written to out, 0 if cap is too small. */
typedef struct { uint8_t cc[3]; } tr_rec_ts_t;
size_t tr_rec_ts_size(size_t len);
size_t tr_rec_ts_frame(tr_rec_ts_t *ts, uint8_t *out, size_t cap, const uint8_t *data, size_t len, uint64_t pts90,
                       bool key, bool hevc);
