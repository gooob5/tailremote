#include "encoder/tr_sw_convert.h"

#include <stdlib.h>

/* BT.601 limited-range integer coefficients (8-bit fixed point). */
static inline uint8_t clamp_u8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
static inline uint8_t rgb_y(int r, int g, int b) { return clamp_u8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16); }
static inline uint8_t rgb_u(int r, int g, int b) { return clamp_u8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128); }
static inline uint8_t rgb_v(int r, int g, int b) { return clamp_u8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128); }

int tr_sw_bgrx_to_i420(const uint8_t *src, uint32_t src_w, uint32_t src_h, uint32_t src_stride,
                       int y_invert,
                       uint8_t *yp, uint32_t y_stride,
                       uint8_t *up, uint32_t u_stride,
                       uint8_t *vp, uint32_t v_stride,
                       uint32_t dst_w, uint32_t dst_h) {
    if (!src || !yp || !up || !vp || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) return -1;
    if ((dst_w & 1u) || (dst_h & 1u)) return -1;
    if (src_stride < src_w * 4u) return -1;
    if (y_stride < dst_w || u_stride < dst_w / 2 || v_stride < dst_w / 2) return -1;

    /* Column map (nearest neighbour), fixed-point 16.16. */
    uint32_t *xmap = (uint32_t *)malloc(sizeof(uint32_t) * dst_w);
    if (!xmap) return -1;
    uint64_t xstep = ((uint64_t)src_w << 16) / dst_w;
    for (uint32_t x = 0; x < dst_w; x++) {
        uint64_t sx = ((uint64_t)x * xstep + (xstep >> 1)) >> 16;
        xmap[x] = (uint32_t)(sx < src_w ? sx : src_w - 1) * 4u;
    }
    uint64_t ystep = ((uint64_t)src_h << 16) / dst_h;

    for (uint32_t y = 0; y < dst_h; y += 2) {
        const uint8_t *row[2];
        for (int k = 0; k < 2; k++) {
            uint64_t sy = ((uint64_t)(y + (uint32_t)k) * ystep + (ystep >> 1)) >> 16;
            if (sy >= src_h) sy = src_h - 1;
            if (y_invert) sy = src_h - 1 - sy;
            row[k] = src + (size_t)sy * src_stride;
        }
        uint8_t *y0 = yp + (size_t)y * y_stride;
        uint8_t *y1 = y0 + y_stride;
        uint8_t *uo = up + (size_t)(y / 2) * u_stride;
        uint8_t *vo = vp + (size_t)(y / 2) * v_stride;
        for (uint32_t x = 0; x < dst_w; x += 2) {
            const uint8_t *p00 = row[0] + xmap[x];
            const uint8_t *p01 = row[0] + xmap[x + 1];
            const uint8_t *p10 = row[1] + xmap[x];
            const uint8_t *p11 = row[1] + xmap[x + 1];
            y0[x]     = rgb_y(p00[2], p00[1], p00[0]);
            y0[x + 1] = rgb_y(p01[2], p01[1], p01[0]);
            y1[x]     = rgb_y(p10[2], p10[1], p10[0]);
            y1[x + 1] = rgb_y(p11[2], p11[1], p11[0]);
            int r = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
            int g = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
            int b = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
            uo[x / 2] = rgb_u(r, g, b);
            vo[x / 2] = rgb_v(r, g, b);
        }
    }
    free(xmap);
    return 0;
}
