#pragma once
/*
 * The viewer's microphone as a source on this host, like Steam Remote Play's
 * "Steam Streaming Microphone": games and voice chat can pick it.
 */
#include <stddef.h>
#include <stdint.h>

#define TR_MIC_RATE 24000 /* mono, signed 16-bit little endian */

void tr_mic_open(void);  /* add the source (no-op when present) */
void tr_mic_write(const uint8_t *pcm, size_t len);
void tr_mic_close(void); /* remove it, also one left by an earlier run */
