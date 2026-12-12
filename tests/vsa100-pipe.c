/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The portable pipeline (pt_vsa100_pipe.h, integer iterators) against the pipeline it replaced
 * (vsa100-pipe-old.h, doubles): two cards get the same random registers and triangles, one draws with the model, the
 * other with the old code; memory, counters, the stipple register and the start values must stay equal. Cases whose
 * iterators need more than 53 bits are outside what the doubles held exactly: those are counted, not compared. */
#include "vsa100_pixel.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vsa100-texel-old.h"
#include "vsa100-pipe-old.h"

enum {
    AUX_AT = 0x100000,
    SECOND = 0x200000,
    COMPARE = 0x400000
};
static PtVsa100 card[2]; /* the model, the old code */
static uint8_t ram[2][PT_VSA_RAM];
/* A register write to both cards; the old planes follow the gradient registers. */
static int both(unsigned reg, uint32_t value) {
    int rc[2];
    for (unsigned i = 0; i < 2; i++) {
        uint32_t w = value;
        rc[i] = pt_vsa100_mmio(&card[i], 0, 0x200000 + reg * 4, 4, 1, &w);
    }
    assert(rc[0] == rc[1]);
    if (rc[0] == 1 && reg >= 2 && reg < PATH && reg != 0x20 && reg != 0x40)
        assert(grad_write(&card[1], reg, 7, value));
    return rc[0];
}
static void issue(unsigned reg, uint32_t value, int *ok) {
    uint32_t w = value;
    ok[0] = pt_vsa100_mmio(&card[0], 0, 0x200000 + reg * 4, 4, 1, &w) == 1;
    ok[1] = reg == BEGIN || reg == DRAW ? setup(&card[1], reg == BEGIN) != 0 : direct(&card[1], value) != 0;
}
static void y_origin(uint32_t value) {
    card[0].io[4] = card[1].io[4] = value;
}
#include "vsa100-random.h"
static unsigned kept(unsigned k) {
    return k < 5 ? 12 : 32;
}
/* Whether every iterator of the model's triangle stays within what a double holds exactly. */
static int exact(void) {
    for (unsigned d = 0; d < 3; d++)
        for (unsigned j = 0; j < 12; j++) {
            int64_t p = card[0].raster.plane[d][j];
            if (p == INT64_MAX || p == INT64_MIN || llabs(p) >= (int64_t)1 << (d ? 38 : 51))
                return 0;
        }
    return 1;
}
static void resync(void) {
    memcpy(ram[1], ram[0], PT_VSA_RAM);
    memcpy(card[1].r3, card[0].r3, sizeof card[0].r3);
    for (unsigned d = 0; d < 3; d++)
        for (unsigned j = 0; j < 12; j++)
            old_plane[d][j] = ldexp((double)card[0].raster.plane[d][j], -(int)kept(j));
}
static char why[96];
static int same(int whole) {
    static const unsigned regs[] = {PIX_IN, CHROMA_FAIL, DEPTH_FAIL, ALPHA_FAIL, PIX_OUT, ST_FAIL, TRI_COUNT, STIPPLE};
    for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; i++)
        if (card[0].r3[regs[i]] != card[1].r3[regs[i]]) {
            snprintf(why, sizeof why, "register %x: %08x, old %08x", regs[i] * 4, card[0].r3[regs[i]],
                     card[1].r3[regs[i]]);
            return 0;
        }
    for (unsigned d = 0; d < 3; d++)
        for (unsigned j = 0; j < 12; j++)
            if (ldexp((double)card[0].raster.plane[d][j], -(int)kept(j)) != old_plane[d][j]) {
                snprintf(why, sizeof why, "plane %u.%u: %.17g, old %.17g", d, j,
                         ldexp((double)card[0].raster.plane[d][j], -(int)kept(j)), old_plane[d][j]);
                return 0;
            }
    size_t bytes = whole ? PT_VSA_RAM : COMPARE;
    if (!memcmp(ram[0], ram[1], bytes))
        return 1;
    for (unsigned i = 0; i < bytes; i++)
        if (ram[0][i] != ram[1][i]) {
            snprintf(why, sizeof why, "memory %06x: %02x, old %02x", i, ram[0][i], ram[1][i]);
            break;
        }
    return 0;
}
int main(int argc, char **argv) {
    unsigned cases = argc > 1 ? (unsigned)atoi(argv[1]) : 6000;
    for (unsigned i = 0; i < 2; i++) {
        assert(pt_vsa100_init(&card[i], ram[i], PT_VSA_RAM, NULL, 0, NULL, 0) == 1);
        uint32_t cfg = 2;
        assert(pt_vsa100_config(&card[i], 4, 4, 1, &cfg) == 1);
    }
    for (unsigned a = 0; a < COMPARE; a++)
        ram[0][a] = ram[1][a] = (uint8_t)rnd();
    resync();
    unsigned drawn = 0, refused = 0, wide = 0, differ = 0;
    uint64_t before[8] = {0}, total[8] = {0};
    static const unsigned counter[] = {PIX_IN, CHROMA_FAIL, DEPTH_FAIL, ALPHA_FAIL, PIX_OUT, ST_FAIL, TRI_COUNT};
    for (unsigned n = 0; n < cases; n++) {
        uint64_t at = seed;
        if (n % 4 == 0)
            state();
        if (pick(3))
            both(NOP, 3);
        int ok[2] = {1, 1}, setup_mode = pick(40);
        for (unsigned i = 0; i < 7; i++)
            before[i] = card[0].r3[counter[i]];
        if (setup_mode) {
            both(SETUP, (rnd() & 0xff) | (pick(30) ? 1u << 16 : 0) | (pick(30) ? 1u << 17 : 0) | (rnd() & 1) << 18);
            for (unsigned k = 0; k < 3 + rnd() % 3 && ok[0] && ok[1]; k++)
                setup_vertex(!k, ok);
        } else
            direct_triangle(ok);
        for (unsigned i = 0; i < 7; i++)
            total[i] += (card[0].r3[counter[i]] - before[i]) & 0xffffff;
        drawn++;
        if (ok[0] == ok[1] && same(n % 512 == 511 || n + 1 == cases)) {
            refused += !ok[0];
            continue;
        }
        if (!exact()) { /* the doubles rounded: not a difference of the pipelines */
            wide++;
            resync();
            continue;
        }
        differ++;
        fprintf(stderr, "case %u (seed %016llx, %s): the model %s, the old code %s; %s\n ", n, (unsigned long long)at,
                setup_mode ? "setup" : "direct", ok[0] ? "drew" : "refused", ok[1] ? "drew" : "refused",
                ok[0] == ok[1] ? why : "");
        static const unsigned show[] = {FBZ,        PATH,  ALPHA, FOG,    RENDER, STENCIL, ST_OP, COMBINE, COLOR_STRIDE,
                                        AUX_STRIDE, CLIPX, CLIPY, CLIPX1, CLIPY1, SLI,     AA,    STIPPLE, ZA};
        for (unsigned i = 0; i < sizeof show / sizeof show[0]; i++)
            fprintf(stderr, " %x=%08x", show[i] * 4, card[0].r3[show[i]]);
        fputc('\n', stderr);
        if (differ > 4)
            break;
        resync();
    }
    printf("vsa100-pipe: %u cases, %llu triangles, %llu pixels in, %llu out; failed chroma %llu, depth %llu, alpha "
           "%llu, stencil %llu; %u refused alike, %u beyond 53 bits, %u differ\n",
           drawn, (unsigned long long)total[6], (unsigned long long)total[0], (unsigned long long)total[4],
           (unsigned long long)total[1], (unsigned long long)total[2], (unsigned long long)total[3],
           (unsigned long long)total[5], refused, wide, differ);
    /* every branch the counters name was taken, and nearly every case was compared */
    assert(!differ && total[0] > 100 * (uint64_t)drawn && total[4] > 10 * (uint64_t)drawn);
    assert(total[1] && total[2] && total[3] && total[5] && wide * 20 < drawn);
    puts("vsa100-pipe: pass");
    return 0;
}
