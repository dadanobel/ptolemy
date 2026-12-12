/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The texture coordinate and level-of-detail arithmetic of vsa100_texture.c as it was on doubles, before the integer
 * path of pt_vsa100_pipe.h: an oracle for host tests. vsa100-texel-old.h includes this at its end: the texel, level
 * and combine functions here are the ones that file keeps. */
#include <math.h>
static double bound(double x, unsigned size, int clamp) {
    return clamp ? fmin(size + 1, fmax(-1, x)) : fmod(x, 2.0 * size);
}
static int filter_old(const PtVsa100 *v, const PtVsaTmu *u, unsigned level, double s, double t, int linear,
                  uint32_t *out) {
    double sx = bound(ldexp(s, -(int)level) - (linear ? 0.5 : 0), dimension(u, level, 0), u->mode & 64);
    double sy = bound(ldexp(t, -(int)level) - (linear ? 0.5 : 0), dimension(u, level, 1), u->mode & 128);
    int x = (int)floor(sx), y = (int)floor(sy);
    uint32_t q[4];
    PtVsaLevel L = level_cached(u, level);
    if (!texel(v, u, level, &L, x, y, &q[0]))
        return 0;
    if (!linear) {
        *out = q[0];
        return 1;
    }
    if (!texel(v, u, level, &L, x + 1, y, &q[1]) || !texel(v, u, level, &L, x, y + 1, &q[2]) ||
        !texel(v, u, level, &L, x + 1, y + 1, &q[3]))
        return 0;
    unsigned a = (unsigned)((sx - x) * 256), b = (unsigned)((sy - y) * 256);
    if (u->init & (1u << 26)) {
        a &= 240;
        b &= 240;
    }
    uint32_t pixel = 0;
    for (unsigned j = 0; j < 32; j += 8) {
        unsigned top = ((q[0] >> j) & 255) * (256 - a) + ((q[1] >> j) & 255) * a;
        unsigned bottom = ((q[2] >> j) & 255) * (256 - a) + ((q[3] >> j) & 255) * a;
        pixel |= ((top * (256 - b) + bottom * b) >> 16) << j;
    }
    *out = pixel;
    return 1;
}
static int unit_sample_old(const PtVsa100 *v, const PtVsaTmu *u, const double stw[3], const double d[2][3],
                       unsigned x, unsigned y, uint32_t iter, uint32_t *pixel) {
    unsigned fmt = u->mode >> 8 & 15;
    if (((u->mode >> 31) && (fmt == 0 || fmt > 3)) || fmt == 7 ||
        (!(u->combine & (1u << 30)) && ((u->range >> 29) & 3) == 3))
        return 0;
    if ((u->base[0] & 1) && (u->lod & (1u << 19)))
        return 0;
    double s = stw[0], t = stw[1], rho = 0, w = stw[2];
    int perspective = u->mode & 1;
    if (perspective) {
        if (w == 0)
            return 0;
        s /= w;
        t /= w;
    }
    for (unsigned i = 0; i < 2; i++) {
        double ds = d[i][0], dt = d[i][1];
        if (perspective) {
            ds = (ds - s * d[i][2]) / w;
            dt = (dt - t * d[i][2]) / w;
        }
        rho = fmax(rho, hypot(ds, dt));
    }
    if (!isfinite(s) || !isfinite(t) || !isfinite(rho))
        return 0;
    if ((u->mode & 8) && w < 0)
        s = t = 0;
    unsigned maxlevel = u->lod & (1u << 30) ? 11 : 8;
    double lod = (rho > 0 ? log2(rho) : -64) + trex_signed(u->lod >> 12, 6) * 0.25;
    if (u->mode & 16) {
        static const unsigned dither[] = {0, 2, 3, 1};
        lod += dither[(x & 1) + 2 * (y & 1)] * 0.25;
    }
    double lo = (u->lod & 63) * 0.25, hi = fmin(maxlevel, (u->lod >> 6 & 63) * 0.25);
    int minify = lod >= lo;
    if (lo > hi)
        return 0;
    lod = fmin(hi, fmax(lo, lod));
    unsigned l = (unsigned)lod, frac = (unsigned)((lod - l) * 256);
    if (!has_level(u, l)) {
        if (l == maxlevel) {
            if (!l)
                return 0;
            l--;
        } else
            l++;
    }
    uint32_t color = 0, alpha = 0;
    unsigned filterbit = minify ? 1 : 2;
    int linear = (u->mode >> filterbit) & 1;
    if (u->detail & (1u << 21)) {
        int rgb = (u->detail >> (minify ? 17 : 18)) & 1, af = (u->detail >> (minify ? 19 : 20)) & 1;
        if (!filter_old(v, u, l, s, t, rgb, &color))
            return 0;
        if (af != rgb) {
            if (!filter_old(v, u, l, s, t, af, &alpha))
                return 0;
            color = (color & 0xffffff) | (alpha & 0xff000000);
        }
    } else if (!filter_old(v, u, l, s, t, linear, &color))
        return 0;
    unsigned detail = (unsigned)fmin(
        u->detail & 255, fmax(0, (trex_signed(u->detail >> 8, 6) - lod) * ldexp(256, (u->detail >> 14) & 7)));
    return combine(u, color, *pixel, iter, (unsigned)lod, u->lod & (1u << 23) ? 0 : frac, detail, pixel);
}
int pt_vsa100_texture_sample_old(PtVsa100 *v, const double stw[2][3], const double deriv[2][2][3], unsigned x,
                             unsigned y, uint32_t iter, uint32_t *out) {
    uint32_t pixel = 0;
    for (int i = (v->texture.unit[0].combine & (1u << 29)) ? 0 : 1; i >= 0; i--)
        if (!unit_sample_old(v, &v->texture.unit[i], stw[i], deriv[i], x, y, iter, &pixel))
            return pt_vsa100_reject(v, PT_VSA_TEXTURE, 0x300u | ((unsigned)i << 12), 0);
    *out = pixel;
    return PT_VSA_OK;
}
