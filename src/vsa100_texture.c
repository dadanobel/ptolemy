/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Napalm r1.13 sections 8.21, 8.76-82 and 20. Coordinates are in base-level texels. */
/* The registers of the texture units, texture downloads and where the levels of a map lie; the units sample through
 * pt_vsa100_pipe.h, which the shader shares. */
#include "pt_vsa100.h"
#include "pt_vsa100_pipe.h"
#include "pt_vsa100_gpu.h"
#include <stdint.h>
#include <string.h>

int pt_vsa100_texture_reg(PtVsa100 *v, unsigned mask, unsigned off, uint32_t value) {
    for (unsigned i = 0; i < 2; i++)
        if (mask & (1u << i)) {
            PtVsaTmu *u = &v->texture.unit[i];
            switch (off) {
            case 0x134:
                u->key = value;
                break;
            case 0x138:
                u->range = value;
                break;
            case 0x208:
                u->combine = value;
                break;
            case 0x300:
                u->mode = value;
                break;
            case 0x304:
                u->lod = value;
                break;
            case 0x308:
                u->detail = value;
                break;
            case 0x30c:
            case 0x310:
            case 0x314:
            case 0x318:
                u->base[(off - 0x30c) / 4] = value;
                break;
            case 0x31c:
                u->stride = value;
                break;
            case 0x320:
                u->init = value;
                break;
            default: {
                if (off < 0x324 || off > 0x380 || (off & 3))
                    return pt_vsa100_reject(v, PT_VSA_3D, off, 1);
                unsigned j = (off - 0x324) / 4;
                if (j >= 4 && j < 12 && (value >> 31))
                    u->table.palette[((value >> 23) & 254) | (j & 1)] = value & 0xffffff;
                else
                    u->table.ncc[j / 12][j % 12] = value;
            }
            }
        }
    return PT_VSA_OK;
}
static unsigned bytes_per_texel(const PtVsaTmu *u) {
    return pt_vsa_tex_bytes(u->mode);
}
static int has_level(const PtVsaTmu *u, unsigned l) {
    return pt_vsa_tex_has_level(u->lod, l);
}
static uint32_t base_address(const PtVsaTmu *u, unsigned j) {
    return j ? u->base[j] & 0x3fffff0u : (u->base[0] & 0x1fffff0u) | ((u->base[0] & 2u) << 24);
}
static unsigned storage_extent(const PtVsaTmu *u, unsigned level, int rows) {
    return pt_vsa_tex_extent(u->mode, u->lod, level, rows);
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
/* The memory address of byte xbyte of row y of a level, linear or tiled. */
static uint32_t level_address(const PtVsaLevel *L, unsigned xbyte, unsigned y) {
    if (!L->tiled)
        return (L->base + y * L->pitch + xbyte) & 0x3ffffff;
    unsigned bx = L->tx + xbyte, row = L->ty + y;
    return (L->base + ((row / 32) * L->pitch + bx / 128) * 4096 + (row % 32) * 128 + bx % 128) & 0x3ffffff;
}
static uint32_t image_address(const PtVsaTmu *u, unsigned l, unsigned xbyte, unsigned y, int download) {
    PtVsaLevel L = level_at(u, l, download);
    return level_address(&L, xbyte, y);
}
int pt_vsa100_texture_access(PtVsa100 *v, uint32_t off, unsigned n, int wr, uint32_t *p) {
    if (!p || !wr || (n != 1 && n != 2 && n != 4) || (off & (n - 1)))
        return pt_vsa100_reject(v, PT_VSA_TEXTURE, off, wr);
    unsigned unit;
    uint32_t delta;
    if (off >= 0x4000000 && off < 0x8000000) {
        unit = 0;
        delta = off - 0x4000000;
    } else if (off >= 0x600000 && off < 0xa00000) {
        unit = (off - 0x600000) >> 21;
        delta = off & 0x1fffff;
    } else
        return pt_vsa100_reject(v, PT_VSA_TEXTURE, off, wr);
    const PtVsaTmu *u = &v->texture.unit[unit];
    unsigned tile = u->base[0] & 1, b = bytes_per_texel(u),
             lg = (b == 4   ? 2
                   : b == 2 ? 1
                            : 0),
             dim = (u->lod & (1u << 30)) ? 10 : 8;
    unsigned lane = ((u->lod >> 25 & 1) ? 3 : 0) ^ ((u->lod >> 26 & 1) ? 2 : 0);
    unsigned fmt = u->mode >> 8 & 15;
    if (tile && (u->mode >> 31) && (fmt == 0 || fmt > 3))
        return pt_vsa100_reject(v, PT_VSA_TEXTURE, off, wr);
    uint32_t address[4];
    for (unsigned i = 0; i < n; i++) {
        uint32_t d = (delta + i) ^ lane;
        if (!tile)
            address[i] = (base_address(u, 0) + d) & 0x3ffffff;
        else {
            unsigned x = d & ((1u << (dim + lg)) - 1), y = (d >> (dim + lg)) & ((1u << dim) - 1),
                     l = d >> (2 * dim + lg) & 15;
            if (u->mode >> 31) {
                unsigned xbits = dim + (fmt == 1 ? 1 : 2), ybits = dim - 2;
                x = d & ((1u << xbits) - 1);
                y = (d >> xbits) & ((1u << ybits) - 1);
                l = (d >> (xbits + ybits)) & 15;
            }
            if (l > ((u->lod & (1u << 30)) ? 11 : 8) || (u->lod & (1u << 19)))
                return pt_vsa100_reject(v, PT_VSA_TEXTURE, off, wr);
            address[i] = image_address(u, l, x, y, 1);
        }
        if (address[i] >= PT_VSA_RAM)
            return pt_vsa100_reject(v, PT_VSA_TEXTURE, off, wr);
    }
    for (unsigned i = 0; i < n; i++) {
        pt_vsa100_gpu_touch_for(v, address[i], 1, PT_VSA_FLUSH_TEXTURE); /* texels or pixels of the batch */
        v->ram[address[i]] = (uint8_t)(*p >> (8 * i));
    }
    return PT_VSA_OK;
}
/* The registers of the units a state samples, as the samplers of pt_vsa100_pipe.h read them. The pipeline asks for
 * the same levels of the same registers triangle after triangle (u640: level_at was a fifth of the texture time in
 * a Carmageddon race); where they start is kept with the six registers it depends on. */
void pt_vsa100_texture_state(const PtVsa100 *v, PtVsaState *s) {
    for (unsigned i = 0; i < 2; i++) {
        const PtVsaTmu *u = &v->texture.unit[i];
        PtVsaLevelCache *c = (PtVsaLevelCache *)&u->levels;
        uint32_t key[6] = {u->lod, u->mode, u->base[0], u->base[1], u->base[2], u->base[3]};
        if (i && !pt_vsa_tex_first(s)) {
            s->tmu[i] = (PtVsaTmuState){0};
            continue;
        }
        if (!c->valid || memcmp(c->key, key, sizeof key)) {
            for (unsigned l = 0; l < 12; l++) {
                PtVsaLevel L = level_at(u, l, 0);
                c->level[l] = L.tiled ? L.tx | L.ty << 16 : L.base;
            }
            memcpy(c->key, key, sizeof key);
            c->valid = 1;
        }
        s->tmu[i] = (PtVsaTmuState){.mode = u->mode,
                                    .lod = u->lod,
                                    .detail = u->detail,
                                    .base = {u->base[0], u->base[1], u->base[2], u->base[3]},
                                    .init = u->init,
                                    .combine = u->combine,
                                    .key = u->key,
                                    .range = u->range,
                                    .table = i};
        memcpy(s->tmu[i].level, c->level, sizeof c->level);
    }
}
/* One sample of the units as the registers stand: S, T and W of each unit at pixel (x, y) and their steps along X
 * and Y, S and T with the texture units' 18 fraction bits (the planes keep 32), W with 32. */
int pt_vsa100_texture_sample(PtVsa100 *v, const int64_t stw[2][3], const int64_t deriv[2][2][3], unsigned x, unsigned y,
                             uint32_t iter, uint32_t *out) {
    PtVsaState s = {0};
    PtVsaTri t = {.ax = (int)x, .ay = (int)y};
    PtVsaTmuTable table[2] = {v->texture.unit[0].table, v->texture.unit[1].table};
    for (unsigned k = 0; k < 6; k++) {
        int64_t up = k % 3 == 2 ? 1 : 16384;
        t.plane[0][6 + k] = stw[k / 3][k % 3] * up;
        t.plane[1][6 + k] = deriv[k / 3][0][k % 3] * up;
        t.plane[2][6 + k] = deriv[k / 3][1][k % 3] * up;
    }
    pt_vsa100_texture_state(v, &s);
    PtVsaTexColor c = pt_vsa_tri_texture(&t, &s, table, v->ram, (int)x, (int)y, iter);
    if (!c.ok)
        return pt_vsa100_reject(v, PT_VSA_TEXTURE, 0x300u | c.color << 12, 0);
    *out = c.color;
    return PT_VSA_OK;
}
