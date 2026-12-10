/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mip levels in the product Metal executor. A 64x64 RGBA8 texture with seven levels in VRAM, in the layout Tiger's
 * driver uses (observed: levels one after another from the largest, rows of exactly width * 4 bytes), each level one
 * colour; a draw that steps 1, 16 or 64 texels per pixel samples level 0, 4 or 6 (the 1x1 level, whose offset differs
 * from a layout with rows padded to 32 bytes); the first level field (MAX_MIP_LEVEL) starts at level 2; a texture
 * without levels samples level 0 at any step. */
#include "optics-metal.h"
#include "pixel.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
enum {
    C0 = 0x100000,
    TEX = 0x200000,
    N = 64,
    LEVELS = 7
};
static uint32_t colour(unsigned k) {
    return 0xff000000u | (uint32_t)(10 + 30 * k) << 16 | (uint32_t)(255 - 30 * k) << 8 | (53 * k & 255);
} /* 0xAARRGGBB */
static uint32_t sample(void *x, PtRadeon *d, float step, unsigned levels, unsigned first) {
    const float pos[3][2] = {{0, 0}, {2 * N, 0}, {0, 2 * N}};
    for (int v = 0; v < 3; v++) {
        vert[v][1][0] = pos[v][0] / N * step;
        vert[v][1][1] = pos[v][1] / N * step;
    }
    dr.texture[0].levels = (uint8_t)levels;
    dr.texture[0].sampler =
            0x12 | (levels > 1 ? 1u << 8 : 0) | (uint32_t)first << 13; /* repeat, point, nearest level */
    const char *why = NULL;
    int rc = m->draw(x, d, &dr, &why);
    if (rc != OPTICS_EXEC_DONE) {
        fprintf(stderr, "draw: %d %s\n", rc, why ? why : "");
        assert(0);
    }
    for (int i = 0; m->fence(x, d) != OPTICS_FENCE_DONE; i++) {
        assert(i < 5000);
        usleep(1000);
    }
    assert(!m->materialize(x, d, C0, C0 + N * N * 4, 0));
    uint8_t p[4];
    assert(!pt_radeon_vram(d, C0 + (N / 2 * N + N / 2) * 4, p, 4, 0));
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}
int main(void) {
    /* US: TEX LD unit 0 from temp 0 (the varying) into temp 1, then out.rgba = temp 1 (MAD temp1 * 1 + 0). */
    uint32_t fs[] = {8,
                     0,
                     0,
                     0,
                     0,
                     0,
                     0x400000,
                     (1u << 15) | (1u << 6),
                     (7u << 26) | 1u,
                     (1u << 24) | 1u,
                     (21u << 7) | (20u << 14),
                     9u | (17u << 7) | (16u << 14)};
    triangle(N, fs, 0x313);
    assert(us.textures == 1);
    dr.fi.texture_mask = 1;
    dr.cb_offset = C0;
    dr.color_mask = 15;
    dr.texture_mask = 1;
    OpticsTexture *t = &dr.texture[0];
    t->offset = TEX;
    t->width = t->height = t->pitch = N;
    t->format = 0xc;
    t->layout = OPTICS_PIXEL_RGBA8;
    t->bpp = 4;
    for (int c = 0; c < 4; c++)
        t->select[c] = (uint8_t)c;
    static uint8_t ram[1 << 20];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}};
    PtRadeon *d;
    assert(!pt_radeon_create(&d, &c));
    void *x = m->create(d);
    assert(x);
    static uint8_t level[N * N * 4];
    uint32_t at = TEX;
    for (unsigned k = 0; k < LEVELS; k++) { /* bytes R, G, B, A of each texel */
        unsigned w = N >> k, n = w * w * 4;
        uint32_t col = colour(k);
        for (unsigned i = 0; i < n; i += 4) {
            level[i] = (uint8_t)(col >> 16);
            level[i + 1] = (uint8_t)(col >> 8);
            level[i + 2] = (uint8_t)col;
            level[i + 3] = 255;
        }
        assert(!pt_radeon_vram(d, at, level, n, 1));
        at += n;
    }
    static const struct {
        float step;
        unsigned levels, first, expect;
    } cases[] = {{1, LEVELS, 0, 0},
                 {16, LEVELS, 0, 4},
                 {64, LEVELS, 0, 6}, /* the 1x1 level at TEX + 21840 (rows padded to 32 bytes: + 21888) */
                 {1, LEVELS, 2, 2}, /* MAX_MIP_LEVEL 2 */
                 {16, 1, 0, 0}}; /* no levels: level 0 */
    int bad = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        uint32_t got = sample(x, d, cases[i].step, cases[i].levels, cases[i].first), want = colour(cases[i].expect);
        if (got != want) {
            fprintf(stderr, "case %u (step %g, levels %u, first %u): %08x, want level %u %08x\n", i, cases[i].step,
                    cases[i].levels, cases[i].first, got, cases[i].expect, want);
            bad++;
        }
    }
    if (bad)
        for (unsigned k = 0; k < LEVELS; k++)
            fprintf(stderr, "level %u = %08x\n", k, colour(k));
    /* Paint mip zero on the GPU. TEX+N*N*4 and following levels keep their original guest bytes. */
    for (unsigned cropped = 0; cropped < 2; cropped++) {
        uint32_t paint_at = 0x300000 + 4096 * cropped;
        uint8_t paint[4] = {0x56, 0x34, (uint8_t)(0x12 + cropped), 0xff};
        uint32_t painted = 0xff563412 + cropped;
        assert(!pt_radeon_vram(d, paint_at, paint, sizeof paint, 1));
        dr.cb_offset = TEX;
        dr.cb_select = 0x39; /* RGBA bytes in memory, as configured for the source texture */
        t->offset = paint_at;
        t->width = t->height = t->pitch = t->levels = 1;
        t->sampler = 0x12;
        const char *why = NULL;
        assert(m->draw(x, d, &dr, &why) == OPTICS_EXEC_DONE);
        dr.cb_offset = C0;
        dr.cb_select = 0;
        t->offset = TEX;
        t->width = cropped ? N / 2 : N;
        t->pitch = t->height = N;
        uint32_t base = sample(x, d, 1, 1, 0);
        /* Both widths use the same guest pitch for level zero. Level one starts after it. */
        uint32_t mip = sample(x, d, 1, 2, 1);
        uint32_t reloaded_base = sample(x, d, 1, 2, 0);
        if (base != painted || mip != colour(1) || reloaded_base != painted) {
            fprintf(stderr, "owned %s: base %08x mip %08x reloaded %08x expected %08x %08x %08x\n",
                    cropped ? "crop" : "full", base, mip, reloaded_base, painted, colour(1), painted);
            bad++;
        }
    }
    assert(!bad);
    m->destroy(x, d);
    pt_radeon_close(d);
    puts("PASS: mip levels (Tiger layout), nearest level by texel step, first level, no levels, GPU-owned base with a mip chain");
    return 0;
}
