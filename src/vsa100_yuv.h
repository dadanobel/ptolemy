/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_VSA100_YUV_H
#define PT_VSA100_YUV_H
#include <stdint.h>

/* Napalm packed 4:2:2. Studio-range coefficients from 3dfx Texus2, in thousandths. */
static inline uint32_t vsa_yuv_rgb(uint32_t pair, unsigned x, int uyvy) {
    int y = (int)((pair >> (16 * (x & 1) + 8 * uyvy)) & 255) - 16;
    int u = (int)((pair >> (8 * !uyvy)) & 255) - 128;
    int v = (int)((pair >> (16 + 8 * !uyvy)) & 255) - 128;
    int components[] = {1164 * y + 1596 * v, 1164 * y - 391 * u - 813 * v, 1164 * y + 2018 * u};
    uint32_t rgb = 0;
    for (unsigned i = 0; i < 3; i++) {
        int c = (components[i] + 500) / 1000;
        rgb = (rgb << 8) | (unsigned)(c < 0 ? 0 : c > 255 ? 255 : c);
    }
    return rgb;
}
#endif
