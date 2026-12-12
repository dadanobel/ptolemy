/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The texture units as vsa100_texture.c sampled them before the samplers of pt_vsa100_pipe.h: an oracle for host
 * tests, included by the test itself. The code is that file's, from bytes_per_texel to pt_vsa100_texture_sample,
 * as it was; three things differ: the palette and the NCC tables are read from where they now lie (u->table), a
 * level's place is worked out anew for every texel (the cache went with the code), and the entry is named
 * pt_vsa100_texture_sample_before. The arithmetic on doubles of vsa100-texture-old.h follows at the end. */
#include "pt_vsa100.h"
#include "pt_vsa100_pipe.h"
#include <stdint.h>
#include <string.h>

static unsigned bytes_per_texel(const PtVsaTmu *u) {
    unsigned f = (u->mode >> 8) & 15;
    return f == 15 ? 4 : (f < 8 ? 1 : 2);
}
static unsigned dimension(const PtVsaTmu *u, unsigned level, int vertical) {
    int exp = (u->lod & (1u << 30) ? 11 : 8) - (int)level;
    if (vertical == (int)((u->lod >> 20) & 1))
        exp -= (int)((u->lod >> 21) & 3);
    return exp > 0 ? 1u << exp : 1;
}
static int has_level(const PtVsaTmu *u, unsigned l) {
    return !(u->lod & (1u << 19)) || (l & 1) == ((u->lod >> 18) & 1);
}
static uint32_t base_address(const PtVsaTmu *u, unsigned j) {
    return j ? u->base[j] & 0x3fffff0u : (u->base[0] & 0x1fffff0u) | ((u->base[0] & 2u) << 24);
}
static unsigned storage_extent(const PtVsaTmu *u, unsigned level, int rows) {
    unsigned n = dimension(u, level, rows);
    if (!(u->mode >> 31))
        return rows ? n : n * bytes_per_texel(u);
    if (rows)
        return (n + 3) / 4;
    unsigned fmt = u->mode >> 8 & 15;
    return fmt == 1 ? ((n + 7) / 8) * 16 : ((n + 3) / 4) * 16;
}
/* Where one level starts: base and pitch for linear maps, rectangle offsets and tile stride for tiled ones. */
typedef struct {
    uint32_t base;
    unsigned tx, ty, pitch, tiled;
} PtVsaLevel;
/* Large linear maps place the 256-wide level at texBaseAddr (figure on p.234). */
static PtVsaLevel level_at(const PtVsaTmu *u, unsigned l, int download) {
    unsigned large = (u->lod >> 30) & 1, multi = !download && (u->lod & (1u << 24));
    unsigned first = multi ? (l < 3 ? l : 3) : 0;
    PtVsaLevel L = {base_address(u, first), 0, 0, 0, u->base[0] & 1};
    if (!L.tiled) {
        unsigned origin = (!multi && large) ? 3 : first;
        for (unsigned j = l < origin ? l : origin; j < (l < origin ? origin : l); j++)
            if (has_level(u, j)) {
                uint32_t count = storage_extent(u, j, 0) * storage_extent(u, j, 1);
                L.base = l < origin ? L.base - count : L.base + count;
            }
        L.pitch = storage_extent(u, l, 0);
        return L;
    }
    /* Successive rectangles fold right then down. The terminal tail stacks vertically (pp.232,234). */
    unsigned tail = large ? 6 : 3;
    for (unsigned j = first; j < l; j++) {
        if (j >= tail) {
            if (j == tail)
                L.tx += storage_extent(u, j, 0);
            else
                L.ty += storage_extent(u, j, 1);
        } else if (j % 3 == 1)
            L.ty += storage_extent(u, j, 1);
        else
            L.tx += storage_extent(u, j, 0);
    }
    L.pitch = u->base[0] >> 25;
    return L;
}
static uint32_t level_address(const PtVsaLevel *L, unsigned xbyte, unsigned y) {
    if (!L->tiled)
        return (L->base + y * L->pitch + xbyte) & 0x3ffffff;
    unsigned bx = L->tx + xbyte, row = L->ty + y;
    return (L->base + ((row / 32) * L->pitch + bx / 128) * 4096 + (row % 32) * 128 + bx % 128) & 0x3ffffff;
}
static PtVsaLevel level_cached(const PtVsaTmu *u, unsigned l) {
    return level_at(u, l, 0);
}
static int trex_signed(unsigned field, unsigned bits) {
    unsigned sign = 1u << (bits - 1);
    return (int)(field & (sign - 1)) - (int)(field & sign);
}

static unsigned trex_sat(int a) { return a < 0 ? 0u : (a > 255 ? 255u : (unsigned)a); }

static unsigned trex_expand(unsigned field, unsigned bits) {
    field &= (1u << bits) - 1;
    unsigned result = field, count = bits;
    while (count < 8) {
        result = (result << bits) | field;
        count += bits;
    }
    return result >> (count - 8);
}

static uint32_t trex_decode(const PtVsaTmu *u, unsigned fmt, unsigned texel) {
    unsigned a = 255, r = 0, g = 0, b = 0;
    if (fmt == 15)
        return texel;
    if (fmt == 6) {
        uint32_t color = u->table.palette[texel & 255], out = 0;
        for (unsigned i = 0; i < 4; i++)
            out |= trex_expand(color >> (6 * i), 6) << (8 * i);
        return out;
    }
    if (fmt == 0 || fmt == 8) {
        if (fmt == 8)
            a = texel >> 8;
        r = trex_expand(texel >> 5, 3);
        g = trex_expand(texel >> 2, 3);
        b = trex_expand(texel, 2);
    } else if (fmt == 1 || fmt == 9) {
        const uint32_t *n = u->table.ncc[(u->mode >> 5) & 1];
        unsigned yi = (texel >> 4) & 15;
        int lum = (n[yi >> 2] >> ((yi & 3) * 8)) & 255;
        uint32_t i = n[4 + ((texel >> 2) & 3)], q = n[8 + (texel & 3)];
        if (fmt == 9)
            a = texel >> 8;
        r = trex_sat(lum + trex_signed(i >> 18, 9) + trex_signed(q >> 18, 9));
        g = trex_sat(lum + trex_signed(i >> 9, 9) + trex_signed(q >> 9, 9));
        b = trex_sat(lum + trex_signed(i, 9) + trex_signed(q, 9));
    } else if (fmt == 5 || fmt == 14) {
        a = fmt == 5 ? 255 : texel >> 8;
        return (a << 24) | u->table.palette[texel & 255];
    } else if (fmt == 2 || fmt == 3 || fmt == 4 || fmt == 13) {
        r = g = b = fmt == 4 ? trex_expand(texel, 4) : texel & 255;
        if (fmt == 2)
            a = r;
        if (fmt == 4)
            a = trex_expand(texel >> 4, 4);
        if (fmt == 13)
            a = texel >> 8;
    } else if (fmt == 10 || fmt == 11) {
        if (fmt == 11)
            a = (texel & 0x8000) ? 255 : 0;
        unsigned gbits = fmt == 10 ? 6 : 5;
        r = trex_expand(texel >> (5 + gbits), 5);
        g = trex_expand(texel >> 5, gbits);
        b = trex_expand(texel, 5);
    } else if (fmt == 12) {
        a = trex_expand(texel >> 12, 4);
        r = trex_expand(texel >> 8, 4);
        g = trex_expand(texel >> 4, 4);
        b = trex_expand(texel, 4);
    } else
        return 0; /* Reserved texture format. */
    return (a << 24) | (r << 16) | (g << 8) | b;
}

/* Napalm 8.76, 20.2 and 3dfx Texus2 DXT encodings. The RGB block follows the alpha block. */
/* A block (8 or 16 bytes) and a texel (1, 2 or 4) are aligned to their size inside a 128-byte tile row or a linear
 * row, so their bytes are consecutive in memory. */
static int compressed_texel(const PtVsa100 *v, const PtVsaTmu *u, const PtVsaLevel *L, unsigned x, unsigned y,
                            uint32_t *out) {
    unsigned f = (u->mode >> 8) & 15, n = f == 1 ? 8 : 16, slot = (y % 4) * 4 + x % 4;
    uint8_t block[16];
    uint32_t p = level_address(L, (x / 4) * n, y / 4);
    if (p + n > PT_VSA_RAM)
        return 0;
    memcpy(block, v->ram + p, n);
    const uint8_t *rgb = block + n - 8;
    unsigned p0 = rgb[0] + 256u * rgb[1], p1 = rgb[2] + 256u * rgb[3];
    unsigned index = (rgb[4 + slot / 4] >> (2 * (slot & 3))) & 3;
    uint32_t c0 = trex_decode(u, 10, p0), c1 = trex_decode(u, 10, p1), value = 0;
    unsigned alpha = 255;
    if (f == 2)
        alpha = 17 * ((block[slot / 2] >> (4 * (slot & 1))) & 15);
    if (f == 3) {
        uint64_t selectors = 0;
        for (unsigned i = 0; i < 6; i++)
            selectors |= (uint64_t)block[2 + i] << (8 * i);
        unsigned choice = (selectors >> (3 * slot)) & 7, a = block[0], b = block[1];
        if (choice < 2)
            alpha = block[choice];
        else if (a > b)
            alpha = ((8 - choice) * a + (choice - 1) * b) / 7;
        else if (choice < 6)
            alpha = ((6 - choice) * a + (choice - 1) * b) / 5;
        else
            alpha = choice == 7 ? 255 : 0;
    }
    if (f == 1 && index == 3 && p0 <= p1) {
        *out = 0;
        return 1;
    }
    for (unsigned j = 0; j < 24; j += 8) {
        unsigned a = (c0 >> j) & 255, b = (c1 >> j) & 255;
        unsigned ch = index == 0             ? a
                      : index == 1           ? b
                      : (f == 1 && p0 <= p1) ? (a + b) / 2
                      : index == 2           ? (2 * a + b) / 3
                                             : (a + 2 * b) / 3;
        value |= ch << j;
    }
    *out = value | alpha << 24;
    return 1;
}

static int coordinate(int x, unsigned size, int clamp, int mirror) {
    if (clamp)
        return x < 0 ? 0 : ((unsigned)x >= size ? (int)size - 1 : x);
    unsigned q = (unsigned)x & (2 * size - 1);
    return mirror && q >= size ? (int)(2 * size - 1 - q) : (int)(q & (size - 1));
}
static int texel(const PtVsa100 *v, const PtVsaTmu *u, unsigned level, const PtVsaLevel *L, int x, int y,
                 uint32_t *out) {
    unsigned sx = coordinate(x, dimension(u, level, 0), u->mode & 64, u->lod & (1u << 28));
    unsigned sy = coordinate(y, dimension(u, level, 1), u->mode & 128, u->lod & (1u << 29));
    if (u->mode >> 31)
        return compressed_texel(v, u, L, sx, sy, out);
    unsigned b = bytes_per_texel(u), bits = 0;
    uint32_t pos = level_address(L, sx * b, sy);
    if (pos + b > PT_VSA_RAM)
        return 0;
    for (unsigned i = 0; i < b; i++)
        bits |= (uint32_t)v->ram[pos + i] << (8 * i);
    *out = trex_decode(u, (u->mode >> 8) & 15, bits);
    return 1;
}
/* The texel, or the four around the point weighed, of a level at the pixel's S, T and W (planes of 18, 18 and 32
 * fraction bits); origin: the coordinates read as 0. */
static int filter(const PtVsa100 *v, const PtVsaTmu *u, unsigned level, const int64_t stw[3], int origin, int linear,
                  uint32_t *out) {
    PtVsaTexel cx = pt_vsa_tex_coordinate(origin ? 0 : stw[0], stw[2], u->mode & 1, level, linear,
                                          dimension(u, level, 0), u->mode & 64);
    PtVsaTexel cy = pt_vsa_tex_coordinate(origin ? 0 : stw[1], stw[2], u->mode & 1, level, linear,
                                          dimension(u, level, 1), u->mode & 128);
    int x = cx.at, y = cy.at;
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
    unsigned a = cx.weight, b = cy.weight;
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
static int tx_transform(int x, unsigned type) {
    switch (type & 3) {
    case 1:
        return -x;
    case 2:
        return 255 - x;
    case 3:
        return x - 128;
    default:
        return x;
    }
}
static int combine(const PtVsaTmu *u, uint32_t sample, uint32_t incoming, uint32_t iter, unsigned level, unsigned frac,
                   unsigned detail, uint32_t *result) {
    unsigned out = 0;
    uint32_t ext = u->combine;
    for (unsigned j = 0; j < 32; j += 8) {
        int alpha = (j == 24);
        unsigned ctl = (u->mode >> (alpha ? 21 : 12)) & 511;
        unsigned other = (incoming >> j) & 255, local = (sample >> j) & 255, acol = sample >> 24, ao = incoming >> 24;
        unsigned ic = (iter >> j) & 255, ia = iter >> 24, rc = (u->range >> j) & 255, ra = u->range >> 24,
                 kc = (u->key >> j) & 255, ka = u->key >> 24;
        unsigned os[] = {other, ao, local, acol, ic, ia, rc, ra}, ls[] = {local, acol, other, ao, ic, ia, kc, ka};
        unsigned ms[] = {local, 0, other, 0, ic, ia, rc, ra};
        unsigned amux[] = {ao, acol, ia, ra}, almux[] = {acol, ao, ia, ka};
        unsigned lo = alpha ? almux[(ext >> 18) & 3] : ls[(ext >> 3) & 7];
        unsigned ot = alpha ? amux[(ext >> 16) & 3] : os[ext & 7];
        unsigned extra = ms[(ext >> 6) & 7],
                 factors[] = {0, lo, ao, acol, detail, frac, alpha ? ia : 0, alpha ? ra : extra};
        unsigned factor = factors[(ctl >> 2) & 7];
        if ((!(ctl & 32)) ^ ((u->mode >> 30) & level & 1))
            factor ^= 255;
        int a = tx_transform((ctl & 1) ? 0 : ot, ext >> (alpha ? 21 : 9));
        unsigned li = (ext >> (alpha ? 23 : 11)) & 3;
        int lv = (ctl & 2) ? (int)lo : 0;
        int b = li == 0 ? -lv : li == 1 ? lv : li == 2 ? 255 - lv : lv - 128;
        int product = (a + b) * (int)(factor + 1);
        int scaled = product >= 0 ? product / 256 : -((-product + 255) / 256);
        unsigned add[4] = {0, lo, acol, ic};
        scaled += (int)(add[(ctl >> 6) & 3] ^ (((ext >> (alpha ? 25 : 13)) & 1) ? 255 : 0));
        unsigned mod = (ext >> (alpha ? 26 : 14)) & 3;
        if (mod == 3)
            return 0;
        unsigned c = trex_sat(scaled * (1 << mod));
        if (ctl & 256)
            c ^= 255;
        out |= c << j;
    }
    *result = out;
    return 1;
}
static int unit_sample(const PtVsa100 *v, const PtVsaTmu *u, const int64_t stw[3], const int64_t d[2][3], unsigned x,
                       unsigned y, uint32_t iter, uint32_t *pixel) {
    unsigned fmt = u->mode >> 8 & 15;
    if (((u->mode >> 31) && (fmt == 0 || fmt > 3)) || fmt == 7 ||
        (!(u->combine & (1u << 30)) && ((u->range >> 29) & 3) == 3))
        return 0;
    if ((u->base[0] & 1) && (u->lod & (1u << 19)))
        return 0;
    if ((u->mode & 1) && !stw[2])
        return 0;
    PtVsaTexLevel lv = pt_vsa_tex_level(
            pt_vsa_tex_rho(stw[0], stw[1], stw[2], d[0][0], d[0][1], d[0][2], d[1][0], d[1][1], d[1][2], u->mode & 1),
            u->lod, u->mode, u->detail, x, y);
    if (!lv.ok)
        return 0;
    int origin = (u->mode & 8) && stw[2] < 0, minify = lv.minify;
    unsigned maxlevel = u->lod & (1u << 30) ? 11 : 8, l = lv.level;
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
        if (!filter(v, u, l, stw, origin, rgb, &color))
            return 0;
        if (af != rgb) {
            if (!filter(v, u, l, stw, origin, af, &alpha))
                return 0;
            color = (color & 0xffffff) | (alpha & 0xff000000);
        }
    } else if (!filter(v, u, l, stw, origin, linear, &color))
        return 0;
    return combine(u, color, *pixel, iter, lv.level, u->lod & (1u << 23) ? 0 : lv.fraction, lv.detail, pixel);
}
int pt_vsa100_texture_sample_before(PtVsa100 *v, const int64_t stw[2][3], const int64_t deriv[2][2][3], unsigned x,
                                    unsigned y, uint32_t iter, uint32_t *out) {
    uint32_t pixel = 0;
    for (int i = (v->texture.unit[0].combine & (1u << 29)) ? 0 : 1; i >= 0; i--)
        if (!unit_sample(v, &v->texture.unit[i], stw[i], deriv[i], x, y, iter, &pixel))
            return pt_vsa100_reject(v, PT_VSA_TEXTURE, 0x300u | ((unsigned)i << 12), 0);
    *out = pixel;
    return PT_VSA_OK;
}
#include "vsa100-texture-old.h"
