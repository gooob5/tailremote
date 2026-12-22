#ifndef TR_SCALE_H
#define TR_SCALE_H
#include <stdint.h>
#include <stdlib.h>

/* Where a destination pixel lies between two source pixels (weight of the second, of 256). */
static inline void tr_scale_pos(uint32_t d, uint32_t dst, uint32_t src, uint32_t *a, uint32_t *b, uint32_t *w) {
    int64_t num = (2LL * (int64_t)d + 1) * (int64_t)src - (int64_t)dst;
    const int64_t max = 2LL * (int64_t)(src - 1U) * (int64_t)dst;
    if (num < 0) num = 0;
    if (num > max) num = max;
    const int64_t pos = (num << 8) / (2LL * (int64_t)dst);
    *a = (uint32_t)(pos >> 8);
    *b = *a + 1U < src ? *a + 1U : src - 1U;
    *w = (uint32_t)(pos & 0xFF);
}

/* Bilinear, 4 bytes a pixel, the last one set to 255. A full-screen 2560x1440 game is scaled for every
 * picture: rows are blended first (vectorized), and the columns' places are worked out once. */
static inline void tr_scale_rgb32(const uint8_t *restrict src, uint32_t src_stride, uint32_t src_w, uint32_t src_h,
                                  uint8_t *restrict dst, uint32_t dst_w, uint32_t dst_h) {
    uint16_t *restrict row = (uint16_t *)malloc((size_t)src_w * 4U * sizeof(*row));
    uint32_t *restrict at = (uint32_t *)malloc((size_t)dst_w * 3U * sizeof(*at));
    if (row && at) {
        for (uint32_t x = 0; x < dst_w; x++) tr_scale_pos(x, dst_w, src_w, &at[x * 3], &at[x * 3 + 1], &at[x * 3 + 2]);
        for (uint32_t y = 0; y < dst_h; y++) {
            uint32_t y0, y1, wy;
            tr_scale_pos(y, dst_h, src_h, &y0, &y1, &wy);
            const uint8_t *restrict r0 = src + (size_t)y0 * src_stride;
            const uint8_t *restrict r1 = src + (size_t)y1 * src_stride;
            const uint16_t w1 = (uint16_t)wy, w0 = (uint16_t)(256 - wy);
            for (size_t i = 0; i < (size_t)src_w * 4U; i++) row[i] = (uint16_t)(r0[i] * w0 + r1[i] * w1);
            uint8_t *restrict out = dst + (size_t)y * dst_w * 4U;
            for (uint32_t x = 0; x < dst_w; x++) {
                const uint16_t *a = row + (size_t)at[x * 3] * 4U, *b = row + (size_t)at[x * 3 + 1] * 4U;
                const uint32_t wb = at[x * 3 + 2], wa = 256 - wb;
                out[x * 4] = (uint8_t)((a[0] * wa + b[0] * wb + 32768) >> 16);
                out[x * 4 + 1] = (uint8_t)((a[1] * wa + b[1] * wb + 32768) >> 16);
                out[x * 4 + 2] = (uint8_t)((a[2] * wa + b[2] * wb + 32768) >> 16);
                out[x * 4 + 3] = 255;
            }
        }
    }
    free(row);
    free(at);
}
#endif
