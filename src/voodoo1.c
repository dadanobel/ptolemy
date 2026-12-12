/* SPDX-License-Identifier: GPL-2.0-or-later */
/* 3dfx SST-1 r1.61, single FBI revision 2 and TREX revision 1. */
#include "pt_voodoo1.h"
#include <limits.h>
#include <math.h>
#include <string.h>

#define V1_F(v, reg) ((v)->fbi[(reg) / 4])
enum {
    V1_STATUS = 0,
    V1_FBZ_REG = 0x110,
    V1_LFB = 0x114,
    V1_SWAP = 0x128,
    V1_INIT4 = 0x200,
    V1_DIM = 0x20c,
    V1_INIT0 = 0x210,
    V1_INIT1 = 0x214,
    V1_INIT2 = 0x218,
    V1_INIT3 = 0x21c,
    V1_DAC = 0x22c
};
enum {
    V1_HALF = 1u << 24
};

static uint32_t v1_bswap(uint32_t n) {
    return n >> 24 | (n >> 8 & 0xff00u) | (n << 8 & 0xff0000u) | n << 24;
}

/* Byte address of pixel x, y of a plane: 0 the front buffer, 1 the back buffer, 2 the auxiliary (depth or alpha)
 * buffer. */
static unsigned v1_pixel_address(const PtVoodoo1 *v, unsigned plane, unsigned x, unsigned y) {
    unsigned bank = plane == 0 ? v->front : plane == 1 ? v->back : 2;
    unsigned base = ((V1_F(v, V1_INIT2) >> 11) & 511u) * 4096u * bank;
    unsigned tiles = (V1_F(v, V1_INIT1) >> 4) & 15;
    unsigned tile = (y / 16) * tiles + x / 64;
    unsigned address = base + 2 * (tile * 1024 + (y & 15) * 64 + (x & 63));
    uint32_t init2 = V1_F(v, V1_INIT2);
    if (init2 & (1u << 20)) {
        /* One populated 64-bit EDO bank. The other chip select has no DRAM. */
        unsigned bank_size = (init2 & 2) ? PT_V1_RAM : PT_V1_RAM / 2;
        if (address & bank_size)
            return PT_V1_RAM;
        return address & (bank_size - 1);
    }
    return address & (PT_V1_RAM - 1);
}

static uint16_t v1_get_pixel(const PtVoodoo1 *v, unsigned plane, unsigned x, unsigned y) {
    unsigned p = v1_pixel_address(v, plane, x, y);
    if (p == PT_V1_RAM)
        return UINT16_MAX;
    return (uint16_t)(v->fb[p] | (unsigned)v->fb[p + 1] << 8);
}

static void v1_put_pixel(PtVoodoo1 *v, unsigned plane, unsigned x, unsigned y, uint16_t value) {
    unsigned p = v1_pixel_address(v, plane, x, y);
    if (p == PT_V1_RAM)
        return;
    v->fb[p] = (uint8_t)value;
    v->fb[p + 1] = (uint8_t)(value >> 8);
}

/* 3dfx SST-1 r1.61, sections 5.50-5.56 and 8. One revision-1 TREX. */

enum {
    TX_MODE = 0x300 / 4,
    TX_LOD = 0x304 / 4,
    TX_DETAIL = 0x308 / 4,
    TX_BASE = 0x30c / 4,
    TX_INIT1 = 0x320 / 4,
    TX_NCC = 0x324 / 4,
    TX_RAM_MASK = 0x1fffff,
    TX_BOARD_STRAPS = 0x11
};

static void trex_write_reg(PtVoodoo1 *v, unsigned reg, uint32_t value) {
    unsigned i = reg / 4;
    if (i >= TX_NCC + 4 && i < TX_NCC + 12 && (value >> 31)) {
        unsigned index = ((value >> 23) & 254) | ((i - TX_NCC) & 1);
        v->palette[index] = value & 0xffffff;
        return;
    }
    v->trex[i] = value;
}

static unsigned trex_dim(uint32_t lod, unsigned level, int t) {
    unsigned aspect = (lod >> 21) & 3;
    unsigned shift = level + (t == (int)((lod >> 20) & 1) ? aspect : 0);
    return shift < 8 ? 256u >> shift : 1;
}

static int trex_level_present(uint32_t lod, unsigned level) {
    return !(lod & (1u << 19)) || (level & 1) == ((lod >> 18) & 1);
}

static uint32_t trex_base(const PtVoodoo1 *v, unsigned level, unsigned bytes) {
    uint32_t lod = v->trex[TX_LOD];
    unsigned first = lod & (1u << 24) ? (level < 3 ? level : 3) : 0;
    uint32_t base = (v->trex[TX_BASE + first] & 0x7ffff) * 8;
    /* The size table on p.82 reserves at least a 2x2 tile in each level. */
    for (unsigned i = first; i < level; ++i) {
        if (trex_level_present(lod, i)) {
            unsigned s = trex_dim(lod, i, 0), t = trex_dim(lod, i, 1);
            base += (s < 2 ? 2 : s) * (t < 2 ? 2 : t) * bytes;
        }
    }
    return base & TX_RAM_MASK;
}

static void trex_upload(PtVoodoo1 *v, uint32_t off, uint32_t data) {
    if (off > TX_RAM_MASK || (off & 3))
        return; /* No TREX1, TREX2 or TREX3. */
    uint32_t mode = v->trex[TX_MODE], lod = v->trex[TX_LOD];
    if (lod & (1u << 25))
        data = (data << 24) | ((data << 8) & 0xff0000) | ((data >> 8) & 0xff00) | (data >> 24);
    if (lod & (1u << 26))
        data = (data << 16) | (data >> 16);
    unsigned count = 4;
    uint32_t addr = off;
    if (!(lod & (1u << 27))) {
        unsigned level = (off >> 17) & 15;
        if (level > 8 || !trex_level_present(lod, level))
            return;
        unsigned bytes = ((mode >> 11) & 1) + 1;
        unsigned s = (off >> 1) & 254, t = (off >> 9) & 255;
        if (bytes == 1)
            s = mode >> 31 ? (off & 252) : (s & 252);
        unsigned width = trex_dim(lod, level, 0);
        if (s >= width || t >= trex_dim(lod, level, 1))
            return;
        addr = trex_base(v, level, bytes) + (t * width + s) * bytes;
        if ((width - s) * bytes < count)
            count = (width - s) * bytes;
    }
    for (unsigned i = 0; i < count; ++i)
        v->texture[(addr + i) & TX_RAM_MASK] = (uint8_t)(data >> (8 * i));
}

static int trex_signed(unsigned field, unsigned bits) {
    unsigned sign = 1u << (bits - 1);
    return (int)(field & (sign - 1)) - (int)(field & sign);
}

static unsigned trex_sat(int a) {
    return a < 0 ? 0u : (a > 255 ? 255u : (unsigned)a);
}

/* A field of `bits` bits widened to 8 by repeating its top bits. */
static unsigned trex_expand(unsigned field, unsigned bits) {
    field &= (1u << bits) - 1;
    unsigned result = field, count = bits;
    while (count < 8) {
        result = (result << bits) | field;
        count += bits;
    }
    return result >> (count - 8);
}

static uint32_t trex_decode(const PtVoodoo1 *v, unsigned fmt, unsigned texel) {
    unsigned a = 255, r = 0, g = 0, b = 0;
    if (fmt == 0 || fmt == 8) {
        if (fmt == 8)
            a = texel >> 8;
        r = trex_expand(texel >> 5, 3);
        g = trex_expand(texel >> 2, 3);
        b = trex_expand(texel, 2);
    } else if (fmt == 1 || fmt == 9) {
        const uint32_t *n = v->trex + TX_NCC + (v->trex[TX_MODE] & 32 ? 12 : 0);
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
        return (a << 24) | v->palette[texel & 255];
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

/* A texel column or row inside a level of `size`: clamped, or wrapped. */
static unsigned trex_coord(int i, unsigned size, int clamp) {
    if (clamp && i < 0)
        return 0;
    if (clamp && (unsigned)i >= size)
        return size - 1;
    return (unsigned)i & (size - 1);
}

typedef struct {
    unsigned format, width, height;
    uint32_t base;
    int clamp_s, clamp_t;
} TrexMap;

static uint32_t trex_texel(const PtVoodoo1 *v, const TrexMap *map, int s, int t) {
    unsigned x = trex_coord(s, map->width, map->clamp_s);
    unsigned y = trex_coord(t, map->height, map->clamp_t);
    unsigned bytes = (map->format >> 3) + 1;
    uint32_t addr = map->base + (y * map->width + x) * bytes;
    unsigned texel = v->texture[addr & TX_RAM_MASK];
    if (bytes == 2)
        texel |= (unsigned)v->texture[(addr + 1) & TX_RAM_MASK] << 8;
    return trex_decode(v, map->format, texel);
}

/* Reduce to a finite neighbourhood before converting a projected coordinate to int. */
static double trex_bound(double x, unsigned size, int clamp) {
    if (clamp)
        return fmax(-1.0, fmin((double)size + 1.0, x));
    return isfinite(x) ? fmod(x, (double)size) : 0.0;
}

static uint32_t trex_filter(const PtVoodoo1 *v, unsigned level, int linear, double s, double t) {
    uint32_t mode = v->trex[TX_MODE], lod = v->trex[TX_LOD];
    unsigned fmt = (mode >> 8) & 15;
    TrexMap map = {fmt,
                   trex_dim(lod, level, 0),
                   trex_dim(lod, level, 1),
                   trex_base(v, level, (fmt >> 3) + 1),
                   (mode >> 6) & 1,
                   (mode >> 7) & 1};
    double ss = trex_bound(ldexp(s, -(int)level) - (linear ? 0.5 : 0), map.width, map.clamp_s);
    double tt = trex_bound(ldexp(t, -(int)level) - (linear ? 0.5 : 0), map.height, map.clamp_t);
    int x = (int)floor(ss), y = (int)floor(tt);
    uint32_t a = trex_texel(v, &map, x, y);
    if (!linear)
        return a;
    uint32_t b = trex_texel(v, &map, x + 1, y), c = trex_texel(v, &map, x, y + 1);
    uint32_t d = trex_texel(v, &map, x + 1, y + 1), color = 0;
    unsigned fs = (unsigned)((ss - x) * 256), ft = (unsigned)((tt - y) * 256);
    for (unsigned shift = 0; shift < 32; shift += 8) {
        unsigned top = ((a >> shift) & 255) * (256 - fs) + ((b >> shift) & 255) * fs;
        unsigned bottom = ((c >> shift) & 255) * (256 - fs) + ((d >> shift) & 255) * fs;
        color |= ((top * (256 - ft) + bottom * ft) >> 16) << shift;
    }
    return color;
}

static double trex_lod_base(double dsdx, double dtdx, double dsdy, double dtdy) {
    double span = fmax(hypot(dsdx, dtdx), hypot(dsdy, dtdy));
    return span > 0 ? log2(span) : -INFINITY;
}

static uint32_t trex_combine(uint32_t mode, uint32_t local, unsigned lod, unsigned detail, unsigned frac) {
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        unsigned ctl = mode >> (shift == 24 ? 21 : 12);
        unsigned c = (local >> shift) & 255, a = local >> 24;
        unsigned factors[] = {0, c, 0, a, detail, frac, 0, 0};
        unsigned multiplier = factors[(ctl >> 2) & 7];
        int invert_factor = !(ctl & 32);
        if ((mode & (1u << 30)) && (lod & 1))
            invert_factor = !invert_factor;
        if (invert_factor)
            multiplier ^= 255;
        /* The upstream input of the single-TREX profile is tied to zero. */
        int scaled = ctl & 2 ? -(int)((c * (multiplier + 1) + 255) / 256) : 0;
        unsigned add = (ctl >> 6) & 3;
        if (add == 1)
            scaled += c;
        if (add == 2)
            scaled += a;
        unsigned out = trex_sat(scaled);
        if (ctl & 256)
            out ^= 255;
        result |= out << shift;
    }
    return result;
}

static uint32_t trex_sample(const PtVoodoo1 *v, double s, double t, double w, double lodbase, int x, int y) {
    /* Configuration sense drives the texture output bus. One rev-1 TREX,
     * 2 MiB, board strap profile 0x11. The public SST spec omits the pins. */
    if (v->trex[TX_INIT1] & (1u << 18))
        return TX_BOARD_STRAPS;
    uint32_t mode = v->trex[TX_MODE], reg = v->trex[TX_LOD];
    if (mode & 1) {
        if (w == 0 || ((mode & 8) && w < 0)) {
            s = t = 0;
        } else {
            s /= w;
            t /= w;
        }
        lodbase = w == 0 ? 8 : lodbase - log2(fabs(w));
    }
    double biased = lodbase + trex_signed(reg >> 12, 6) * 0.25;
    if (mode & 16) {
        static const unsigned dither[2][2] = {{0, 2}, {3, 1}};
        biased += dither[(unsigned)y & 1][(unsigned)x & 1] * 0.25;
    }
    double lo = (reg & 63) * 0.25, hi = ((reg >> 6) & 63) * 0.25;
    double bounded = fmin(8.0, fmin(hi, fmax(lo, biased)));
    unsigned level = (unsigned)bounded;
    unsigned fraction = (reg & (1u << 23)) ? 0 : (unsigned)((bounded - level) * 256.0);
    unsigned stored = level;
    if (!trex_level_present(reg, stored))
        stored = stored < 8 ? stored + 1 : 7;
    uint32_t c = trex_filter(v, stored, !!(mode & (biased < lo ? 4u : 2u)), s, t);
    uint32_t td = v->trex[TX_DETAIL];
    double detail = ldexp(trex_signed(td >> 8, 6) - lodbase, (int)((td >> 14) & 7));
    unsigned factor = (unsigned)fmax(0, fmin((double)(td & 255), detail));
    return trex_combine(mode, c, level, factor, fraction);
}
/* 3dfx SST-1 specification r1.61, §§5.2–5.36 and 9.4. */

enum {
    V1_PATH = 0x104 / 4,
    V1_FOG = 0x108 / 4,
    V1_ALPHA = 0x10c / 4,
    V1_RASTER_FBZ = 0x110 / 4,
    V1_LR = 0x118 / 4,
    V1_YCLIP = 0x11c / 4,
    V1_FOG_COLOR = 0x12c / 4,
    V1_ZA = 0x130 / 4,
    V1_KEY = 0x134 / 4,
    V1_STIPPLE = 0x140 / 4,
    V1_C0 = 0x144 / 4,
    V1_C1 = 0x148 / 4,
    V1_IN = 0x14c / 4,
    V1_CHROMA_FAIL,
    V1_Z_FAIL,
    V1_A_FAIL,
    V1_OUT,
    V1_FOG_TABLE
};

static unsigned v1_limit(int64_t value, unsigned maximum) {
    if (value <= 0)
        return 0;
    return value >= maximum ? maximum : (unsigned)value;
}

/* Division rounded toward negative infinity, including negative gradients. */
static int64_t v1_floor_div(int64_t n, int64_t d) {
    return n / d - (n % d < 0);
}

static int64_t v1_signed(uint32_t value, unsigned bits) {
    uint32_t sign = UINT32_C(1) << (bits - 1);
    return (int64_t)(value & (sign - 1)) - (int64_t)(value & sign);
}

static void v1_count(PtVoodoo1 *v, unsigned index) {
    v->fbi[index] = (v->fbi[index] + 1) & 0xffffff;
}

/* A triangle setup register (vertex, start value or gradient) for the chips in chipmask (FBI, TREX). */
static void v1_setup_write(PtVoodoo1 *v, unsigned offset, unsigned chipmask, uint32_t data) {
    unsigned slot = (offset & 127) / 4;
    unsigned attr = slot % 8;
    int vertex = slot < 8, color = attr <= 2 || attr == 4;
    int texcoord = !vertex && (attr == 5 || attr == 6);
    int reciprocal = !vertex && attr == 7;
    unsigned chips = vertex || reciprocal ? 3 : texcoord ? 2 : 1;
    unsigned bits = vertex ? 16 : color && !texcoord && !reciprocal ? 24 : 32;
    unsigned frac = vertex ? 4 : reciprocal ? 32 : texcoord ? 18 : 12;
    int64_t value;
    if (offset & 128) {
        float f;
        memcpy(&f, &data, sizeof f);
        /* The specification does not define conversion of out-of-range FP input. */
        int64_t bound = INT64_C(1) << (reciprocal ? 47 : bits - 1);
        double scaled = ldexp((double)f, (int)frac);
        if (isnan(scaled))
            value = 0;
        else if (scaled >= (double)bound)
            value = bound - 1;
        else if (scaled <= -(double)bound)
            value = -bound;
        else
            value = (int64_t)scaled;
    } else {
        value = v1_signed(data, bits);
        if (reciprocal)
            value *= 4; /* PCI 2.30, internal 16.32. */
    }
    for (unsigned chip = 0; chip < 2; ++chip)
        if (chips & chipmask & (1u << chip))
            v->setup[chip][slot] = value;
}

static unsigned v1_chan(uint32_t argb, unsigned channel) {
    return (argb >> (8 * channel)) & 255;
}

/* An explicit Bayer phase for the two ordered matrix sizes (§5.19). */
static unsigned v1_dither(unsigned x, unsigned y, uint32_t mode) {
    static const unsigned char rank[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    if (mode & (1u << 11))
        return (rank[y & 1][x & 1] & 12);
    return rank[y & 3][x & 3];
}

/* A colour channel to `bits` bits; dithered with the matrix rank when fbzMode asks (bit 8). */
static unsigned v1_quant(unsigned value, unsigned bits, unsigned rank, uint32_t mode) {
    if (!(mode & 256))
        return value >> (8 - bits);
    unsigned max = (1u << bits) - 1;
    return (value * max * 16 + rank * 255) / (255 * 16);
}

static uint16_t v1_rgb565(uint32_t argb, unsigned x, unsigned y, uint32_t mode) {
    unsigned rank = v1_dither(x, y, mode);
    return (uint16_t)((v1_quant(v1_chan(argb, 2), 5, rank, mode) << 11) |
                      (v1_quant(v1_chan(argb, 1), 6, rank, mode) << 5) | v1_quant(v1_chan(argb, 0), 5, rank, mode));
}

static unsigned v1_dest_chan(uint16_t old, unsigned c, unsigned rank, uint32_t mode) {
    unsigned bits = c == 1 ? 6 : 5, max = (1u << bits) - 1;
    unsigned code = (old >> (c == 2 ? 11 : c == 1 ? 5 : 0)) & max;
    if ((mode & (1u << 19)) && (mode & 256)) {
        /* Recover a representative of the same dithered bin. */
        int scaled = (int)(code * 16) - (int)rank;
        return scaled > 0 ? ((unsigned)scaled * 255 + max * 16 - 1) / (max * 16) : 0;
    }
    return (code << (8 - bits)) | (code >> (2 * bits - 8));
}

static int v1_clip(const PtVoodoo1 *v, unsigned x, unsigned y) {
    uint32_t lr = v->fbi[V1_LR], yy = v->fbi[V1_YCLIP];
    return x >= ((lr >> 16) & 1023) && x < (lr & 1023) && y >= ((yy >> 16) & 1023) && y < (yy & 1023);
}

static unsigned v1_raster_y(const PtVoodoo1 *v, unsigned y) {
    if (v->fbi[V1_RASTER_FBZ] & (1u << 17))
        return ((v->fbi[0x21c / 4] >> 22) - y) & 1023;
    return y;
}

/* Inverted mantissa and carry-in on the two adders in figure 5.19, p. 44. */
static int v1_wdepth(int64_t w) {
    if (w < 0 || w >= INT64_C(0x100000000))
        return 0;
    uint32_t hi = (uint32_t)w >> 16;
    if (!hi)
        return 65535;
    unsigned exponent = 0;
    while (!(hi & 0x8000)) {
        hi <<= 1;
        ++exponent;
    }
    return (int)((exponent << 12) | ((~hi >> 3) & 4095)) + 1;
}

/* Reserved encodings have no pixel oracle. Count once at command issue. */
static int v1_raster_state_valid(const PtVoodoo1 *v, int lfb) {
    uint32_t path = v->fbi[V1_PATH], fbz = v->fbi[V1_RASTER_FBZ], alpha = v->fbi[V1_ALPHA];
    unsigned cc = (path >> 8) & 511, ac = (path >> 17) & 511;
    int scale_rgb = !(cc & 1) || (cc & 2), scale_a = !(ac & 1) || (ac & 2);
    unsigned rgb_sel = (cc >> 2) & 7, a_sel = (ac >> 2) & 7;
    if ((!lfb && ((fbz >> 14) & 3) >= 2) || ((fbz & 16) && (fbz & (1u << 18))))
        return 0;
    if ((scale_rgb && rgb_sel >= 5) || (scale_a && a_sel >= 5))
        return 0;
    if (!lfb && (((path & 3) == 3 && (!(cc & 1) || (fbz & 2))) ||
                 (((path >> 2) & 3) == 3 &&
                  (!(ac & 1) || (fbz & (1u << 13)) || (scale_rgb && rgb_sel == 2) || (scale_a && a_sel == 2)))))
        return 0;
    if (((path >> 5) & 3) == 3 &&
        ((ac & (2 | 64 | 128)) || (cc & 128) || (scale_rgb && rgb_sel == 3) || (scale_a && (a_sel == 1 || a_sel == 3))))
        return 0;
    if (alpha & 16) {
        unsigned end = (fbz & (1u << 18)) ? 24 : 16;
        for (unsigned shift = 8; shift < end; shift += 4) {
            unsigned factor = (alpha >> shift) & 15;
            if (factor >= 8 && factor < 15)
                return 0;
        }
    }
    return 1;
}

static int v1_compare(unsigned function, unsigned src, unsigned dst) {
    unsigned condition = src < dst ? 1 : src == dst ? 2 : 4;
    return (function & condition) != 0;
}

/* The reverse pin is inverted before XOR, then the hardware adds one. */
static unsigned v1_combine(unsigned ctl, unsigned other, unsigned local, unsigned a_other, unsigned a_local,
                           unsigned tex_alpha) {
    unsigned selector = (ctl >> 2) & 7;
    unsigned scale;
    switch (selector) {
    case 1:
        scale = local;
        break;
    case 2:
        scale = a_other;
        break;
    case 3:
        scale = a_local;
        break;
    case 4:
        scale = tex_alpha;
        break;
    default:
        scale = 0;
        break;
    }
    if (!(ctl & 32))
        scale = 255 - scale;
    int delta = (ctl & 1 ? 0 : (int)other) - (ctl & 2 ? (int)local : 0);
    int value = (int)v1_floor_div(delta * (int)(scale + 1), 256);
    if (ctl & 64)
        value += (int)local;
    else if (ctl & 128)
        value += (int)a_local;
    return v1_limit(value, 255) ^ (ctl & 256 ? 255u : 0u);
}

static unsigned v1_fog_alpha(const PtVoodoo1 *v, uint32_t mode, int wdepth, unsigned za, unsigned iter_alpha) {
    if (mode & 16)
        return za;
    if (mode & 8)
        return iter_alpha;
    unsigned w = v1_limit(wdepth, 65535), i = w >> 10;
    uint32_t pair = v->fbi[V1_FOG_TABLE + i / 2] >> ((i & 1) * 16);
    return v1_limit(((pair >> 8) & 255) + (((pair & 255) * ((w >> 2) & 255)) >> 10), 255);
}

/* Return a factor in 0..256 so AZERO/AONE preserve exact endpoints. */
static unsigned v1_blend_factor(unsigned op, unsigned other, unsigned alpha, unsigned dest_alpha, unsigned unfogged,
                                int destination) {
    switch (op) {
    case 0:
        return 0;
    case 1:
        return alpha + 1;
    case 2:
        return other + 1;
    case 3:
        return dest_alpha + 1;
    case 4:
        return 256;
    case 5:
        return 256 - alpha;
    case 6:
        return 256 - other;
    case 7:
        return 256 - dest_alpha;
    case 15:
        return destination ? unfogged + 1 : (alpha < 255 - dest_alpha ? alpha : 255 - dest_alpha) + 1;
    default:
        return 0;
    }
}

static void v1_shade(PtVoodoo1 *v, unsigned x, unsigned y, unsigned plane, uint32_t iter, uint32_t texel, int64_t z,
                     int64_t w, int lfb) {
    uint32_t mode = v->fbi[V1_RASTER_FBZ], path = v->fbi[V1_PATH], alpha = v->fbi[V1_ALPHA];
    if (plane > 1 || x >= 1024 || y >= 1024 || ((mode & 1) && !v1_clip(v, x, y)))
        return;

    uint32_t stipple = v->fbi[V1_STIPPLE];
    unsigned covered;
    if (mode & (1u << 12))
        covered = (stipple >> (8 * (y & 3) + 7 - (x & 7))) & 1;
    else {
        covered = stipple >> 31;
        v->fbi[V1_STIPPLE] = (stipple << 1) | covered;
    }
    if ((mode & 4) && !covered)
        return;

    unsigned zword = v1_limit(v1_floor_div(z, 4096), 65535);
    int wz = v1_wdepth(w);
    int depth = mode & 8 ? wz : (int)zword;
    if (mode & (1u << 16))
        depth += (int)v1_signed(v->fbi[V1_ZA], 16);
    unsigned write_depth = v1_limit(depth, 65535);
    uint16_t aux = v1_get_pixel(v, 2, x, y);
    if (mode & 16) {
        unsigned compare_depth = mode & (1u << 20) ? v->fbi[V1_ZA] & 65535 : write_depth;
        if (!v1_compare(mode >> 5, compare_depth, aux)) {
            v1_count(v, V1_Z_FAIL);
            return;
        }
    }

    uint32_t c0 = v->fbi[V1_C0], c1 = v->fbi[V1_C1];
    uint32_t sources[] = {iter, texel, c1, 0};
    uint32_t other = lfb ? iter : sources[path & 3];
    unsigned ao = v1_chan(lfb ? iter : sources[(path >> 2) & 3], 3);
    if ((mode & 2) && ((other ^ v->fbi[V1_KEY]) & 0xffffff) == 0) {
        v1_count(v, V1_CHROMA_FAIL);
        return;
    }
    if ((mode & (1u << 13)) && !(ao & 1)) {
        v1_count(v, V1_A_FAIL);
        return;
    }
    unsigned zhigh = ((uint64_t)z >> 20) & 255;
    unsigned alphas[] = {v1_chan(iter, 3), v1_chan(c0, 3), zhigh, 0};
    unsigned al = alphas[(path >> 5) & 3], ta = texel >> 24;
    unsigned a = v1_combine(path >> 17, ao, al, ao, al, ta);
    if ((alpha & 1) && !v1_compare(alpha >> 1, a, alpha >> 24)) {
        v1_count(v, V1_A_FAIL);
        return;
    }
    uint32_t local = ((path & 128) ? (ta & 128) != 0 : (path & 16) != 0) ? c0 : iter;
    uint32_t fog = v->fbi[V1_FOG], color = 0;
    unsigned fa = v1_fog_alpha(v, fog, wz, zhigh, v1_chan(iter, 3));
    unsigned da = mode & (1u << 18) ? aux & 255 : 255;
    uint16_t old = v1_get_pixel(v, plane, x, y);
    unsigned rank = v1_dither(x, y, mode);
    unsigned out_alpha = a;
    for (unsigned c = 0; c < 4; ++c) {
        unsigned src = c == 3 ? a : v1_combine(path >> 8, v1_chan(other, c), v1_chan(local, c), ao, al, ta);
        unsigned before_fog = src;
        if (c != 3 && (fog & 1)) {
            unsigned fc = v1_chan(v->fbi[V1_FOG_COLOR], c);
            int base = fog & 4 ? 0 : (int)src;
            int delta = (fog & 2 ? 0 : (int)fc) - base;
            int term = fog & 32 ? (int)fc : (int)v1_floor_div(delta * (int)(fa + 1), 256);
            src = v1_limit(base + term, 255);
        }
        if (alpha & 16) {
            unsigned dst = c == 3 ? da : v1_dest_chan(old, c, rank, mode);
            unsigned sf = v1_blend_factor((alpha >> (c == 3 ? 16 : 8)) & 15, dst, a, da, before_fog, 0);
            unsigned df = v1_blend_factor((alpha >> (c == 3 ? 20 : 12)) & 15, src, a, da, before_fog, 1);
            src = v1_limit((src * sf + dst * df) / 256, 255);
        }
        if (c == 3)
            out_alpha = src;
        else
            color |= src << (8 * c);
    }
    if (mode & 512)
        v1_put_pixel(v, plane, x, y, v1_rgb565(color, x, y, mode));
    if (mode & 1024)
        v1_put_pixel(v, 2, x, y, (uint16_t)(mode & (1u << 18) ? out_alpha : write_depth));
    v1_count(v, V1_OUT);
}

static void v1_lfb_pixel(PtVoodoo1 *v, unsigned x, unsigned y, unsigned plane, uint32_t argb, uint16_t depth,
                         uint16_t w) {
    /* The board supplies absent inputs from zaColor and color1 (§5.20). */
    v1_shade(v, x, v1_raster_y(v, y), plane, argb, 0, (int64_t)depth * 4096, (int64_t)w * 65536, 1);
}

/* fastfillCMD: the clip rectangle filled with color1 and zaColor, as fbzMode enables the colour and the auxiliary
 * buffer. */
static void v1_fastfill(PtVoodoo1 *v) {
    uint32_t mode = v->fbi[V1_RASTER_FBZ], lr = v->fbi[V1_LR], yy = v->fbi[V1_YCLIP];
    unsigned plane = (mode >> 14) & 3;
    if (plane > 1) {
        ++v->unsupported;
        return;
    }
    uint16_t aux = mode & (1u << 18) ? (uint16_t)(v->fbi[V1_ZA] >> 24) : (uint16_t)v->fbi[V1_ZA];
    for (unsigned j = (yy >> 16) & 1023; j < (yy & 1023); ++j) {
        unsigned y = v1_raster_y(v, j);
        for (unsigned x = (lr >> 16) & 1023; x < (lr & 1023); ++x) {
            if (mode & 512)
                v1_put_pixel(v, plane, x, y, v1_rgb565(v->fbi[V1_C1], x, y, mode));
            if (mode & 1024)
                v1_put_pixel(v, 2, x, y, aux);
            v1_count(v, V1_OUT);
        }
    }
}

typedef struct {
    int x, y;
} V1Vertex;

static int64_t v1_edge(V1Vertex a, V1Vertex b, int x, int y) {
    return (int64_t)(b.x - a.x) * (y - a.y) - (int64_t)(b.y - a.y) * (x - a.x);
}

static int v1_inside(V1Vertex a, V1Vertex b, int x, int y) {
    int64_t e = v1_edge(a, b, x, y);
    return e > 0 || (e == 0 && (b.y < a.y || (b.y == a.y && b.x > a.x)));
}

static int64_t v1_iter(const int64_t *p, unsigned i, int dx, int dy) {
    return p[i] + p[i + 8] * dx + p[i + 16] * dy;
}

static void v1_triangle(PtVoodoo1 *v, uint32_t command) {
    int64_t *f = v->setup[0], *t = v->setup[1];
    V1Vertex a = {(int)f[2], (int)f[3]}, b = {(int)f[4], (int)f[5]}, c = {(int)f[6], (int)f[7]};
    int64_t area = v1_edge(a, b, c.x, c.y);
    if (!area)
        return;
    if ((unsigned)(area < 0) != command >> 31) {
        /* The reference skips the hardware lockup documented in §5.15.1.1. */
        ++v->unsupported;
        return;
    }
    if (!v1_raster_state_valid(v, 0)) {
        ++v->unsupported;
        return;
    }
    V1Vertex order[] = {a, area > 0 ? b : c, area > 0 ? c : b};
    int xmin = a.x, xmax = a.x, ymin = a.y, ymax = a.y;
    for (int i = 1; i < 3; ++i) {
        if (order[i].x < xmin)
            xmin = order[i].x;
        if (order[i].x > xmax)
            xmax = order[i].x;
        if (order[i].y < ymin)
            ymin = order[i].y;
        if (order[i].y > ymax)
            ymax = order[i].y;
    }
    int ax = (int)v1_floor_div(a.x, 16), ay = (int)v1_floor_div(a.y, 16);
    if (v->fbi[V1_PATH] & (1u << 26)) {
        int dx = ax * 16 + 8 - a.x, dy = ay * 16 + 8 - a.y;
        for (unsigned chip = 0; chip < 2; ++chip) {
            int64_t *p = v->setup[chip];
            for (unsigned i = 8; i < 16; ++i) {
                int64_t next = p[i] + v1_floor_div(p[i + 8] * dx + p[i + 16] * dy, 16);
                /* Keep repeated in-place corrections within the 48-bit iterator. */
                int64_t lim = INT64_C(1) << 47;
                p[i] = next < -lim ? -lim : next >= lim ? lim - 1 : next;
            }
        }
    }
    /* Coverage is tested at pixel centres. Reversing the edge order preserves shared-edge ownership. */
    xmin = (int)v1_floor_div(xmin + 7, 16);
    xmax = (int)v1_floor_div(xmax - 8, 16);
    ymin = (int)v1_floor_div(ymin + 7, 16);
    ymax = (int)v1_floor_div(ymax - 8, 16);
    int step = area > 0 ? 1 : -1;
    unsigned plane = (v->fbi[V1_RASTER_FBZ] >> 14) & 3;
    int textured = (v->fbi[V1_PATH] & (1u << 27)) && !(v->fbi[0x21c / 4] & 64);
    double lod = textured ? trex_lod_base(t[21] / 262144.0, t[22] / 262144.0, t[29] / 262144.0, t[30] / 262144.0) : 0;
    for (int y = ymin; y <= ymax; ++y) {
        for (int x = step > 0 ? xmin : xmax; x >= xmin && x <= xmax; x += step) {
            int sx = 16 * x + 8, sy = 16 * y + 8;
            if (!v1_inside(order[0], order[1], sx, sy) || !v1_inside(order[1], order[2], sx, sy) ||
                !v1_inside(order[2], order[0], sx, sy))
                continue;
            v1_count(v, V1_IN);
            if (x < 0 || x >= 1024 || y < 0 || y >= 1024)
                continue;
            int dx = x - ax, dy = y - ay;
            uint32_t iter = 0;
            static const unsigned channels[4] = {10, 9, 8, 12};
            for (unsigned i = 0; i < 4; ++i)
                iter |= (uint32_t)v1_limit(v1_floor_div(v1_iter(f, channels[i], dx, dy), 4096), 255) << (i * 8);
            uint32_t texel = 0;
            if (textured) {
                double s = v1_iter(t, 13, dx, dy) / 262144.0;
                double tt = v1_iter(t, 14, dx, dy) / 262144.0;
                double w = v1_iter(t, 15, dx, dy) / 4294967296.0;
                texel = trex_sample(v, s, tt, w, lod, x, y);
            }
            v1_shade(v, (unsigned)x, v1_raster_y(v, (unsigned)y), plane, iter, texel, v1_iter(f, 11, dx, dy),
                     v1_iter(f, 15, dx, dy), 0);
        }
    }
}

static unsigned v1_expand5(unsigned x) {
    return x << 3 | x >> 2;
}
static unsigned v1_expand6(unsigned x) {
    return x << 2 | x >> 4;
}

uint32_t pt_voodoo1_scanout(const PtVoodoo1 *v, unsigned x, unsigned y) {
    uint32_t dimensions = V1_F(v, V1_DIM);
    /* TechWorks sst1InitVideo programs the inclusive last column, and line count. */
    if (v->clock_stopped || x > (dimensions & 1023) || y >= (dimensions >> 16 & 1023) || (V1_F(v, V1_INIT1) & 0x1100))
        return 0;
    unsigned pix = v1_get_pixel(v, 0, x, y);
    unsigned rgb[3] = {v1_expand5(pix & 31), v1_expand6(pix >> 5 & 63), v1_expand5(pix >> 11)};
    uint32_t result = 0;
    for (unsigned c = 0; c < 3; c++) {
        unsigned index = rgb[c] >> 3, fraction = rgb[c] & 7, shift = c * 8;
        unsigned lo = v->clut[index] >> shift & 255, hi = v->clut[index + 1] >> shift & 255;
        result |= ((lo * (8 - fraction) + hi * fraction) / 8) << shift;
    }
    return result;
}

/* fbiInit3 bit 12 reads 0 on this board, and for such a board the guest's library (3DfxGlideLib2.x, code 0x156e8)
 * picks fbiInit0 bit 0 = 0 to give the monitor to the host's video and 1 to take it; its start-up writes 0x410. */
int pt_voodoo1_vga_pass(const PtVoodoo1 *v) {
    return !(V1_F(v, V1_INIT0) & 1);
}

void pt_voodoo1_snoop(PtVoodoo1 *v, uint32_t address, int io, int write) {
    unsigned match = 1u | ((unsigned)!!io << 1) | ((unsigned)!write << 2);
    for (unsigned i = 0; i < 2; i++) {
        unsigned rule = v->init_enable >> (4 + 3 * i) & 7;
        unsigned mask = io ? UINT32_MAX : ~3u;
        if (rule == match && ((address ^ v->snoop[i]) & mask) == 0)
            V1_F(v, V1_INIT0) &= ~1u;
    }
}

/* A write of dacData: the RAMDAC register its address bits name, written, or read into the value fbiInit2 returns; the
 * PLLs and the palette behind it. */
static void v1_dac(PtVoodoo1 *v, uint32_t value) {
    unsigned address = value >> 8 & 7, read = value >> 11 & 1;
    uint8_t data = (uint8_t)value;
    if (address != 2)
        v->dac_hidden = 0;
    switch (address) {
    case 0:
    case 3:
        if (read)
            data = (uint8_t)v->dac_index;
        else {
            v->dac_index = data;
            v->dac_part = 0;
            v->dac_read_mode = address == 3;
            if (v->dac_read_mode) {
                memcpy(v->dac_rgb, v->dac_palette[v->dac_index], 3);
                v->dac_index = (v->dac_index + 1) & 255;
            }
        }
        break;
    case 1:
        if (read)
            data = v->dac_rgb[v->dac_part];
        else
            v->dac_rgb[v->dac_part] = data & 63;
        if (++v->dac_part == 3) {
            if (read)
                memcpy(v->dac_rgb, v->dac_palette[v->dac_index], 3);
            else
                memcpy(v->dac_palette[v->dac_index], v->dac_rgb, 3);
            v->dac_index = (v->dac_index + 1) & 255;
            v->dac_part = 0;
        }
        break;
    case 2:
        if (v->dac_hidden == 4) {
            if (read)
                data = v->dac_cmd;
            else
                v->dac_cmd = data;
            v->dac_hidden = 0;
        } else if (read) {
            data = v->dac_mask;
            v->dac_hidden++;
        } else {
            v->dac_mask = data;
            v->dac_hidden = 0;
        }
        break;
    case 4:
    case 7:
        if (read)
            data = (uint8_t)v->pll_index;
        else {
            v->pll_index = data & 15;
            v->pll_part = 0;
        }
        break;
    case 5: {
        unsigned i = v->pll_index;
        int writable = i <= 7 || i == 10 || i == 11 || i == 14;
        if (read)
            data = v->pll[i][v->pll_part];
        else if (writable)
            v->pll[i][v->pll_part] = data;
        if (++v->pll_part == 2 || i == 14) {
            v->pll_part = 0;
            v->pll_index = (i + 1) & 15;
        }
        break;
    }
    case 6:
        if (read)
            data = v->dac_cmd;
        else
            v->dac_cmd = data;
        break;
    }
    if (read)
        v->dac_sample = data;
}

int pt_voodoo1_init(PtVoodoo1 *v, uint8_t *fb, size_t nf, uint8_t *texture, size_t nt) {
    if (!v || !fb || !texture || nf < PT_V1_RAM || nt < PT_V1_RAM)
        return 0;
    uintptr_t a = (uintptr_t)fb, b = (uintptr_t)texture;
    if ((a > b ? a - b : b - a) < PT_V1_RAM)
        return 0;
    memset(v, 0, sizeof(*v));
    v->fb = fb;
    v->texture = texture;
    v->back = 1;
    v->bar = 0xff000000u;
    v->irq_line = 5;
    v->dac_mask = 255;
    V1_F(v, V1_INIT0) = 0x410; /* the host's video passes on reset */
    V1_F(v, V1_INIT1) = 0x201102;
    V1_F(v, V1_INIT2) = 0x80000040;
    V1_F(v, V1_INIT3) = 0x001e4800;
    V1_F(v, V1_INIT4) = 1;
    /* Integrated Circuit Systems ICS5342 GENDAC, pp. 11-13, 21. */
    static const uint8_t clocks[8][2] = {{0x7d, 0x50}, {0x55, 0x49}, {0x2a, 0x43}, {0x77, 0x4a},
                                         {0x79, 0x49}, {0x6f, 0x47}, {0x74, 0x2b}, {0x71, 0x29}};
    memcpy(v->pll, clocks, sizeof(clocks));
    v->pll[10][0] = 0x4f;
    v->pll[10][1] = 0x2b;
    v->pll[11][0] = 0x79;
    v->pll[11][1] = 0x2e;
    return 1;
}

static int v1_packed(unsigned fmt) {
    return fmt <= 2 || fmt == 15;
}
static unsigned v1_color_lanes(unsigned color, unsigned lane) {
    return (lane & 1) ? ((color & 31) << 11 | (color & 0x7e0) | color >> 11) : color;
}

static void v1_lfb_write(PtVoodoo1 *v, unsigned off, unsigned bytes, uint32_t value) {
    uint32_t mode = V1_F(v, V1_LFB), fbz = V1_F(v, V1_FBZ_REG), za = V1_F(v, 0x130);
    unsigned fmt = mode & 15, plane = mode >> 4 & 3, lane = mode >> 9 & 3;
    int packed = v1_packed(fmt), pipeline = (mode & 256) != 0;
    if (plane > 1 || fmt == 3 || (fmt >= 6 && fmt < 12) || (bytes == 2 && !packed) ||
        (pipeline && !v1_raster_state_valid(v, 1))) {
        v->unsupported++;
        return;
    }
    unsigned enables = 3;
    if (bytes == 2) {
        enables = 1u << ((off >> 1) & 1);
        if (enables == 2)
            value <<= 16;
    }
    if (mode & 0x1000) {
        value = v1_bswap(value);
        enables = (enables >> 1) | (enables << 1 & 2);
    }
    if ((mode & 0x800) && fmt != 4 && fmt != 5) {
        value = value >> 16 | value << 16;
        enables = (enables >> 1) | (enables << 1 & 2);
    }
    unsigned index = (off & ~3u) / (packed ? 2u : 4u), y = index >> 10;
    if (!pipeline && (mode & 0x2000))
        y = ((V1_F(v, V1_INIT3) >> 22) - y) & 1023;
    for (unsigned i = 0; i < (packed ? 2u : 1u); i++) {
        if (!(enables & (1u << i)))
            continue;
        unsigned x = (index + i) & 1023, p = value >> (16 * i) & 65535;
        unsigned depth = za & 65535, a = za >> 24;
        unsigned rgb = V1_F(v, 0x148) & 0xffffff;
        if (fmt == 15)
            depth = p;
        else if (fmt == 4 || fmt == 5) {
            uint32_t argb = lane & 2 ? value >> 8 | value << 24 : value;
            rgb = argb & 0xffffff;
            if (fmt == 5)
                a = argb >> 24;
        } else {
            unsigned r, g, b;
            if (fmt == 0 || fmt == 12) {
                r = v1_expand5(p >> 11);
                g = v1_expand6(p >> 5 & 63);
                b = v1_expand5(p & 31);
            } else {
                if (fmt == 2 || fmt == 14)
                    a = ((p >> (lane & 2 ? 0 : 15)) & 1) * 255;
                if (lane & 2)
                    p >>= 1;
                r = v1_expand5(p >> 10 & 31);
                g = v1_expand5(p >> 5 & 31);
                b = v1_expand5(p & 31);
            }
            rgb = r << 16 | g << 8 | b;
            if (fmt >= 12)
                depth = value >> 16;
        }
        if ((lane & 1) && fmt != 15)
            rgb = (rgb & 0xff00) | (rgb >> 16) | ((rgb & 255) << 16);
        if (pipeline) {
            unsigned w = mode & 0x4000 ? za & 65535 : depth;
            v1_lfb_pixel(v, x, y, plane, (uint32_t)a << 24 | rgb, (uint16_t)depth, (uint16_t)w);
        } else {
            if (fmt != 15) {
                v1_put_pixel(v, plane, x, y, v1_rgb565(rgb, x, y, fbz));
                v1_count(v, V1_OUT);
            }
            if ((fbz & (1u << 18)) && (fmt == 2 || fmt == 5 || fmt == 14))
                v1_put_pixel(v, 2, x, y, (uint16_t)a);
            else if (fmt >= 12)
                v1_put_pixel(v, 2, x, y, (uint16_t)depth);
        }
    }
}

static uint32_t v1_lfb_read(const PtVoodoo1 *v, unsigned off, unsigned bytes) {
    uint32_t mode = V1_F(v, V1_LFB);
    unsigned plane = mode >> 6 & 3, index = (off & ~3u) / 2, y = index >> 10, x = index & 1023;
    if (plane == 3 || !(V1_F(v, V1_INIT1) & 8))
        return 0;
    if (mode & 0x2000)
        y = ((V1_F(v, V1_INIT3) >> 22) - y) & 1023;
    unsigned a = v1_get_pixel(v, plane, x, y), b = v1_get_pixel(v, plane, x + 1, y);
    if (plane < 2) {
        a = v1_color_lanes(a, mode >> 9);
        b = v1_color_lanes(b, mode >> 9);
    }
    uint32_t word = (mode & 0x8000) ? a << 16 | b : b << 16 | a;
    if (mode & 0x10000)
        word = v1_bswap(word);
    return bytes == 2 ? word >> ((off & 2) * 8) & 65535 : word;
}

static unsigned v1_chip(unsigned addr) {
    unsigned chip = addr >> 10 & 15;
    return chip ? chip & 3 : 3;
}

/* The register an address names; with fbiInit3 bit 0 and the address's bit 21, the setup registers' packed (swizzled)
 * order. */
static unsigned v1_reg(const PtVoodoo1 *v, unsigned address) {
    unsigned offset = address & 0x3fc, setup = offset & 127;
    if (offset < 0x100 && setup >= 0x20 && (address & 0x200000) && (V1_F(v, V1_INIT3) & 1)) {
        unsigned packed = (setup - 0x20) / 4;
        offset = (offset & 128) + 32 + (packed / 3) * 4 + (packed % 3) * 32;
    }
    return offset;
}

static int v1_is_swap(unsigned address) {
    return address < 0x400000 && (address & 0x3fc) == V1_SWAP && (v1_chip(address) & 1);
}

/* The front buffer becomes `bank`. */
static void v1_flip(PtVoodoo1 *v, unsigned bank) {
    v->front = bank;
    v->retraces = 0;
    if (v->pending)
        v->pending--;
}

static int v1_execute(PtVoodoo1 *v, unsigned address, uint32_t data) {
    unsigned size = (address & V1_HALF) ? 2 : 4;
    address &= PT_V1_BAR - 1;
    if (V1_F(v, V1_INIT0) & 2)
        return 0;
    if (address >= 0x800000) {
        trex_upload(v, address - 0x800000, data);
        return 1;
    }
    if (address >= 0x400000) {
        v1_lfb_write(v, address - 0x400000, size, data);
        return 1;
    }
    unsigned reg = v1_reg(v, address), chip = v1_chip(address);
    if ((address & 0x200000) && (V1_F(v, V1_INIT0) & 8))
        data = v1_bswap(data);
    if ((reg >= 8 && reg < 0x80) || (reg >= 0x88 && reg < 0x100)) {
        if ((reg & 127) < 32)
            chip |= 2; /* Vertex coordinates always reach TREX. */
        v1_setup_write(v, reg, chip, data);
        return 1;
    }
    if (reg == 0x104)
        v->trex[reg / 4] = data;
    if (!chip)
        return 1;
    if (reg >= 0x300 && reg <= 0x380) {
        if (chip & 2)
            trex_write_reg(v, reg, data);
        return 1;
    }
    if (!(chip & 1))
        return 1;
    switch (reg) {
    case 0:
        break; /* silicon has no pending PCI interrupt */
    case 0x80:
    case 0x100:
        v1_triangle(v, data);
        break;
    case 0x120:
        if (data & 1)
            memset(&V1_F(v, 0x14c), 0, 5 * sizeof(uint32_t));
        break;
    case 0x124:
        v1_fastfill(v);
        break;
    case V1_SWAP: {
        if (v->deferred)
            return 0;
        unsigned next = v->back;
        if (V1_F(v, V1_INIT2) & 16) {
            unsigned free_bank = 3 - v->front - v->back;
            if (data & 1) {
                v->deferred = 1;
                v->deferred_bank = next;
            } else
                v1_flip(v, next);
            v->back = free_bank;
        } else {
            if ((data & 1) && (!v->blank || v->retraces <= ((data >> 1) & 255)))
                return 0;
            v->back = v->front;
            v1_flip(v, next);
        }
        break;
    }
    default:
        if ((reg >= 0x104 && reg <= 0x11c) || (reg >= 0x12c && reg <= 0x134) || (reg >= 0x140 && reg <= 0x148) ||
            (reg >= 0x160 && reg <= 0x1dc))
            V1_F(v, reg) = data;
        else
            v->unsupported++;
    }
    return 1;
}

static void v1_clear_fifo(PtVoodoo1 *v) {
    v->pci_head = v->pci_count = v->mem_head = v->mem_count = 0;
    v->pending = v->deferred = 0;
}

static void v1_initreg(PtVoodoo1 *v, unsigned reg, uint32_t data) {
    if (!(v->init_enable & 1))
        return;
    switch (reg) {
    case V1_INIT0:
        V1_F(v, reg) = data & 0x7fffffdf;
        if (data & 2) {
            v->front = 0;
            v->back = 1;
        }
        if (data & 4)
            v1_clear_fifo(v);
        break;
    case V1_INIT1:
        if ((data | V1_F(v, reg)) & 256)
            v->video_sync = v->scanline = v->video_phase = v->blank = 0;
        V1_F(v, reg) = data & ~0x01000005u;
        break;
    case V1_INIT2:
        V1_F(v, reg) = data & ~12u;
        break;
    case V1_INIT3:
        V1_F(v, reg) = (data & ~0x1f80u) | 0x800;
        break;
    case V1_INIT4:
        V1_F(v, reg) = data & 0x0fffffffu;
        break;
    }
}

/* Writes that do not go through the FIFO (fbiInit0-7, the DAC); 1: taken, 0: a FIFO register. */
static int v1_nonfifo(PtVoodoo1 *v, unsigned address, uint32_t data) {
    unsigned reg = address & 0x3fc;
    if (reg < 0x200 || reg > 0x230)
        return 0;
    if (!(v1_chip(address) & 1))
        return 1;
    if ((address & 0x200000) && (V1_F(v, V1_INIT0) & 8))
        data = v1_bswap(data);
    switch (reg) {
    case V1_INIT0:
    case V1_INIT1:
    case V1_INIT2:
    case V1_INIT3:
    case V1_INIT4:
        v1_initreg(v, reg, data);
        break;
    case 0x208:
        V1_F(v, reg) = data & 0x00ff00ff;
        break;
    case V1_DIM:
        V1_F(v, reg) = data & 0x03ff03ff;
        break;
    case 0x220:
        V1_F(v, reg) = data & 0x03ff00ff;
        break;
    case 0x224:
        V1_F(v, reg) = data & 0x0fff0fff;
        break;
    case 0x228:
        if (!(V1_F(v, V1_INIT1) & 256) && (data >> 24 & 63) <= 32)
            v->clut[data >> 24 & 63] = data & 0xffffff;
        break;
    case V1_DAC:
        v1_dac(v, data);
        break;
    case 0x230:
        V1_F(v, reg) = data & 0xffffff;
        break;
    default:
        break;
    }
    return 1;
}

/* Entries the memory FIFO holds: the frame buffer pages fbiInit4 gives it, while fbiInit0 enables it; 0 otherwise. */
static unsigned v1_mem_capacity(const PtVoodoo1 *v) {
    unsigned cfg = V1_F(v, V1_INIT4), first = (cfg >> 8) & 1023, last = (cfg >> 18) & 1023;
    if (!(V1_F(v, V1_INIT0) & 8192) || last < first)
        return 0;
    unsigned entries = (last - first + 1) * 512;
    return entries > 65536 ? 65536 : entries;
}

/* Half of a memory FIFO entry (address or data word) in its frame buffer page, read or written. */
static uint32_t v1_memory_word(PtVoodoo1 *v, unsigned entry, unsigned part, uint32_t data, int write) {
    unsigned row = v->mem_page;
    unsigned p = (row * 4096 + 8 * entry + 4 * part) & (PT_V1_RAM - 1);
    if (write) {
        for (unsigned b = 0; b < 4; b++)
            v->fb[p + b] = (uint8_t)(data >> (b * 8));
        return data;
    }
    uint32_t value = 0;
    for (unsigned b = 0; b < 4; b++)
        value |= (uint32_t)v->fb[p + b] << (b * 8);
    return value;
}

static void v1_pop_pci(PtVoodoo1 *v) {
    v->pci_head = (v->pci_head + 1) % 64;
    v->pci_count--;
}

/* PCI FIFO entries move to the memory FIFO while the PCI FIFO's free room is at or below fbiInit4's threshold. */
static void v1_spill(PtVoodoo1 *v) {
    unsigned cap = v1_mem_capacity(v), init = V1_F(v, V1_INIT0);
    unsigned low = V1_F(v, V1_INIT4) >> 2 & 63, page = V1_F(v, V1_INIT4) >> 8 & 1023;
    /* Already accepted words retain their backing ring across reconfiguration. */
    if (v->mem_count && (cap != v->mem_limit || page != v->mem_page))
        return;
    if (!v->mem_count) {
        v->mem_page = page;
        v->mem_limit = cap;
        v->mem_head = 0;
    }
    while (v->pci_count && 64 - v->pci_count <= low && v->mem_count < cap) {
        unsigned a = v->pci_fifo[v->pci_head].address;
        unsigned window = a & (PT_V1_BAR - 1);
        if (window >= 0x800000 && !(init & 4096))
            break;
        if (window >= 0x400000 && window < 0x800000 && !(init & 2048))
            break;
        unsigned i = (v->mem_head + v->mem_count) % cap;
        v1_memory_word(v, i, 0, a, 1);
        v1_memory_word(v, i, 1, v->pci_fifo[v->pci_head].data, 1);
        v->mem_count++;
        v1_pop_pci(v);
    }
}

unsigned pt_voodoo1_service(PtVoodoo1 *v, unsigned budget) {
    unsigned done = 0;
    while (done < budget && (v->mem_count || v->pci_count)) {
        if (v->mem_count) {
            unsigned capacity = v->mem_limit;
            if (!capacity ||
                !v1_execute(v, v1_memory_word(v, v->mem_head, 0, 0, 0), v1_memory_word(v, v->mem_head, 1, 0, 0)))
                break;
            v->mem_head = (v->mem_head + 1) % capacity;
            v->mem_count--;
        } else {
            if (!v1_execute(v, v->pci_fifo[v->pci_head].address, v->pci_fifo[v->pci_head].data))
                break;
            v1_pop_pci(v);
        }
        done++;
    }
    return done;
}

void pt_voodoo1_scan(PtVoodoo1 *v, unsigned line, int vsync) {
    if (v->clock_stopped) {
        pt_voodoo1_service(v, 64);
        return;
    }
    v->scanline = vsync || (V1_F(v, V1_INIT1) & 256) ? 0 : line & 4095;
    if (vsync && !v->blank && !(V1_F(v, V1_INIT1) & 256)) {
        if (v->retraces < 256)
            v->retraces++;
        if (v->deferred) {
            v1_flip(v, v->deferred_bank);
            v->deferred = 0;
        }
    }
    v->blank = vsync && !(V1_F(v, V1_INIT1) & 256);
    pt_voodoo1_service(v, 64);
}

void pt_voodoo1_clock(PtVoodoo1 *v, uint64_t now_ns) {
    /* Keep the stand's line period until CLK0 and its FBI divider are modelled. */
    uint64_t tick = now_ns / 31746;
    uint32_t next = V1_F(v, 0x224);
    if (!(next >> 16) || !(next & 4095))
        next = (523u << 16) | 2; /* The 525-line default before both counts are set. */
    uint64_t lines = v->video_started && tick > v->video_tick ? tick - v->video_tick : 0;
    if (!v->video_started || tick > v->video_tick)
        v->video_tick = tick;
    v->video_started = 1;
    if (!v->video_sync)
        v->video_sync = next;
    if (v->clock_stopped || (V1_F(v, V1_INIT1) & 256))
        return;
    /* Phase zero begins the vertical back porch. During VSYNC the off counter reads zero. */
    v->blank = v->video_phase >= (v->video_sync >> 16);
    while (lines) {
        unsigned off = v->video_sync >> 16, total = off + (v->video_sync & 4095);
        /* A whole period at the same phase contributes one rising edge. With waiting work,
         * visit each edge until the swaps retire or the graphics engine stays in reset. */
        if (lines >= total && next == v->video_sync && !v->deferred &&
            ((!v->pci_count && !v->mem_count) || (V1_F(v, V1_INIT0) & 2))) {
            uint64_t frames = lines / total;
            v->retraces += frames < 256u - v->retraces ? (unsigned)frames : 256u - v->retraces;
            lines %= total;
            if (!lines)
                break;
        }
        unsigned boundary = v->video_phase < off ? off : total;
        unsigned step = boundary - v->video_phase;
        if (step > lines)
            step = (unsigned)lines;
        v->video_phase += step;
        lines -= step;
        if (v->video_phase == total) {
            v->video_phase = 0;
            v->video_sync = next; /* A live mode change leaves the current frame intact. */
        }
        pt_voodoo1_scan(v, v->video_phase, v->video_phase >= (v->video_sync >> 16));
    }
}

/* The status register: PCI FIFO room, retrace, busy, the front buffer, memory FIFO room, swaps pending. */
static uint32_t v1_status(const PtVoodoo1 *v) {
    unsigned free = 64 - v->pci_count;
    unsigned mf = 0xffff;
    if (v->mem_count) {
        unsigned cap = v->mem_limit;
        mf = cap > v->mem_count ? cap - v->mem_count : 0;
    }
    unsigned busy = v->pci_count || v->mem_count || v->deferred;
    unsigned pending = v->pending < 7 ? v->pending : 7;
    return (free == 64 ? 63 : free) | (!v->blank ? 64u : 0u) | (busy ? 0x200u : 0u) | (v->front << 10) |
           (mf << 12) | (pending << 28);
}

static uint32_t v1_config_read(PtVoodoo1 *v, unsigned reg) {
    switch (reg) {
    case 0:
        return 0x0001121a;
    case 4:
        return v->command;
    case 8:
        return 2;
    case 16:
        return v->bar;
    case 0x3c:
        return 0x100 | v->irq_line;
    case 0x40:
        return v->init_enable;
    case 0x4c:
        return v1_status(v);
    default:
        return 0;
    }
}

int pt_voodoo1_config(PtVoodoo1 *v, unsigned offset, unsigned size, int write, uint32_t *value) {
    if (!v || !value || (size != 1 && size != 2 && size != 4) || offset > 256 - size || offset % size)
        return PT_V1_BAD_ACCESS;
    unsigned reg = offset & ~3u, shift = (offset & 3) * 8;
    uint32_t mask = (UINT32_MAX >> (32 - size * 8)) << shift;
    uint32_t old = v1_config_read(v, reg);
    if (!write) {
        *value = (old & mask) >> shift;
        if (reg == 0x4c)
            pt_voodoo1_service(v, 1);
    } else {
        if (reg == 0x44 || reg == 0x48)
            old = v->snoop[(reg - 0x44) / 4];
        uint32_t data = (old & ~mask) | ((*value << shift) & mask);
        switch (reg) {
        case 4:
            v->command = data & 2;
            break;
        case 16:
            v->bar = data & 0xff000000;
            break;
        /* TechWorks 3DfxGlideLib2.x: PCI_VCLK_ENABLE / DISABLE, 32-bit strobes. */
        case 0xc0:
        case 0xe0:
            if (size == 4) {
                v->clock_stopped = reg == 0xe0;
                if (v->clock_stopped)
                    v->blank = 0;
            }
            break;
        case 0x3c:
            v->irq_line = data & 255;
            break;
        case 0x40:
            v->init_enable = data & 0xff7;
            break;
        case 0x44:
        case 0x48:
            v->snoop[(reg - 0x44) / 4] = data;
            break;
        default:
            break;
        }
    }
    return PT_V1_OK;
}

int pt_voodoo1_mmio(PtVoodoo1 *v, uint32_t address, unsigned size, int write, uint32_t *value) {
    if (!v || !value)
        return PT_V1_BAD_ACCESS;
    if (!(v->command & 2) || (address & 0xff000000) != v->bar)
        return PT_V1_UNMAPPED;
    unsigned off = address & (PT_V1_BAR - 1);
    if ((size != 4 && !(size == 2 && off >= 0x400000 && off < 0x800000)) || address % size)
        return PT_V1_BAD_ACCESS;
    if (!write) {
        if (off >= 0x800000) {
            *value = 0;
            return PT_V1_OK;
        }
        if (off >= 0x400000) {
            pt_voodoo1_service(v, UINT_MAX);
            if (v->pci_count || v->mem_count)
                return PT_V1_WAIT;
            *value = v1_lfb_read(v, off - 0x400000, size);
        } else {
            unsigned reg = off & 0x3fc;
            if (reg == 0) {
                *value = v1_status(v);
                pt_voodoo1_service(v, 1);
            } else if (reg == 0x204)
                *value = v->scanline;
            else if (reg == V1_INIT2 && (v->init_enable & 4))
                *value = v->dac_sample;
            else if (reg == V1_INIT3 && (v->init_enable & 4)) {
                v->unsupported++;
                *value = 0;
            } else if ((reg >= 0x104 && reg <= 0x11c) || (reg >= 0x140 && reg <= 0x15c) ||
                       (reg >= V1_INIT4 && reg <= V1_INIT3))
                *value = V1_F(v, reg);
            else
                *value = 0; /* Reads of write-only and TREX-only registers are undefined. */
        }
        return PT_V1_OK;
    }
    if (off < 0x400000 && v1_nonfifo(v, off, *value))
        return PT_V1_OK;
    if (!(v->init_enable & 2) || (V1_F(v, V1_INIT0) & 4))
        return PT_V1_OK;
    v1_spill(v);
    if (v->pci_count == 64) {
        pt_voodoo1_service(v, 1);
        v1_spill(v);
        if (v->pci_count == 64)
            return PT_V1_WAIT;
    }
    unsigned entry = (v->pci_head + v->pci_count) % 64;
    v->pci_fifo[entry].address = off | (size == 2 ? V1_HALF : 0);
    v->pci_fifo[entry].data = *value;
    v->pci_count++;
    if (v1_is_swap(off))
        v->pending++;
    v1_spill(v);
    return PT_V1_OK;
}
