#pragma once

/*
 * CPU colour conversion for the software encoder: packed 32-bit BGRx/BGRA
 * (DRM XRGB8888/ARGB8888 in memory order B,G,R,X) -> planar I420, BT.601
 * limited range, with optional nearest-neighbour scaling of the source.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * src:        top-left of the source image
 * src_w/h:    source size in pixels; src_stride in bytes
 * y/u/v:      destination planes; strides in bytes
 * dst_w/h:    destination size (must be even, > 0)
 * y_invert:   source rows are bottom-up
 * Returns 0 on success, -1 on invalid arguments.
 */
int tr_sw_bgrx_to_i420(const uint8_t *src, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                       int y_invert,
                       uint8_t *y, uint32_t y_stride,
                       uint8_t *u, uint32_t u_stride,
                       uint8_t *v, uint32_t v_stride,
                       uint32_t dst_w, uint32_t dst_h);
