/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The texture units of pt_vsa100_pipe.h against the code they replaced: the model samples random texels in random
 * TMU states three ways - the units of the header, vsa100_texture.c's own units as they were before the header had
 * them (vsa100-texel-old.h), and the same with the coordinates and the level of detail on doubles, as they were
 * before that (vsa100-texture-old.h). The first half of the samples has the states the test had when the header got
 * the coordinates; the second half also tiled maps, several base addresses, odd or even levels, palettes and NCC
 * tables, cut filter weights and any combineMode. */
#include "pt_vsa100.h"
#include "pt_vsa100_pipe.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vsa100-texel-old.h"
static PtVsa100 v;
static uint8_t ram[PT_VSA_RAM];
static uint64_t seed = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}
static double unit(void) {
    return (double)(rnd() >> 11) * (1.0 / 9007199254740992.0);
}
static void state(unsigned u, int rich) {
    static const unsigned formats[] = {0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    uint32_t mode = (uint32_t)rnd() & ~(15u << 8 | 1u << 31), lod = (uint32_t)rnd(), detail = (uint32_t)rnd();
    mode |= formats[rnd() % 15] << 8;
    if (rnd() % 8 == 0)
        mode = (mode & ~(15u << 8)) | (uint32_t)(1 + rnd() % 3) << 8 | 1u << 31; /* compressed */
    if (rnd() % 4) { /* mostly an LOD range that holds: min <= max */
        unsigned lo = rnd() % 33, hi = lo + rnd() % (36 - lo);
        lod = (lod & ~0xfffu) | lo | hi << 6;
    }
    lod &= ~(1u << 19); /* with a tiled base this bit is refused */
    if (rnd() % 3)
        detail &= ~(1u << 21);
    pt_vsa100_texture_reg(&v, 1u << u, 0x300, mode);
    pt_vsa100_texture_reg(&v, 1u << u, 0x304, lod);
    pt_vsa100_texture_reg(&v, 1u << u, 0x308, detail);
    pt_vsa100_texture_reg(&v, 1u << u, 0x30c, (uint32_t)(rnd() % 0x600000) & ~15u);
    pt_vsa100_texture_reg(&v, 1u << u, 0x208, rnd() % 4 ? (u ? 0 : 1u << 29) : (uint32_t)rnd());
    pt_vsa100_texture_reg(&v, 1u << u, 0x134, (uint32_t)rnd());
    pt_vsa100_texture_reg(&v, 1u << u, 0x138, (uint32_t)rnd() & ~(3u << 29));
    if (!rich)
        return;
    unsigned tiled = rnd() % 3 == 0;
    if (!tiled && rnd() % 4 == 0)
        pt_vsa100_texture_reg(&v, 1u << u, 0x304, lod | 1u << 19); /* odd or even levels only */
    /* bit 1 of texBaseAddr is bit 25 of the address: outside the memory */
    uint32_t base = ((uint32_t)(rnd() % 0x600000) & ~15u) | tiled | (tiled ? (uint32_t)(1 + rnd() % 16) << 25 : 0);
    pt_vsa100_texture_reg(&v, 1u << u, 0x30c, base | (rnd() % 32 == 0 ? 2 : 0));
    for (unsigned j = 1; j < 4; j++)
        pt_vsa100_texture_reg(&v, 1u << u, 0x30c + 4 * j, (uint32_t)(rnd() % 0x1800000) & ~15u);
    pt_vsa100_texture_reg(&v, 1u << u, 0x320, (uint32_t)rnd());
    for (unsigned j = 0; j < 24; j++)
        pt_vsa100_texture_reg(&v, 1u << u, 0x324 + 4 * j, (uint32_t)rnd());
    for (unsigned k = 0; k < 48; k++)
        pt_vsa100_texture_reg(&v, 1u << u, 0x334 + 4 * (unsigned)(rnd() % 8), 0x80000000u | (uint32_t)rnd());
    if (rnd() % 2) {
        uint32_t ex = (uint32_t)rnd();
        if (rnd() % 16) /* a scale of 8 is refused */
            ex &= ~(1u << 14 | 1u << 26);
        pt_vsa100_texture_reg(&v, 1u << u, 0x208, ex);
    }
    if (rnd() % 8 == 0)
        pt_vsa100_texture_reg(&v, 1u << u, 0x138, (uint32_t)rnd());
}
/* One register of a unit changed alone: the places of the levels, kept with the registers they came from, follow. */
static void tweak(void) {
    unsigned u = rnd() & 1, which = rnd() % 4;
    PtVsaTmu *t = &v.texture.unit[u];
    uint32_t format = (uint32_t)(t->mode >> 31 ? 1 + rnd() % 3 : 2 + rnd() % 14) << 8;
    if (which == 0) /* another texel size: every level but the first moves */
        pt_vsa100_texture_reg(&v, 1u << u, 0x300, (t->mode & ~(15u << 8)) | format);
    else if (which == 1) /* another aspect ratio, a base address per level or one for all */
        pt_vsa100_texture_reg(&v, 1u << u, 0x304, t->lod ^ (1u << (20 + rnd() % 5)));
    else /* one of the four base addresses */
        pt_vsa100_texture_reg(&v, 1u << u, 0x30c + 4 * (unsigned)(rnd() % 4),
                              (t->base[0] & 0xfe000001u) | ((uint32_t)(rnd() % 0x600000) & ~15u));
}
/* The wide arithmetic no sane texture reaches, against the compiler's 128-bit integers. */
static int wide(void) {
    typedef __int128 I;
    typedef unsigned __int128 U;
    for (int n = 0; n < 400000; n++) {
        int64_t a = (int64_t)rnd() >> (rnd() % 64), d = (int64_t)rnd() >> (rnd() % 64);
        unsigned shift = (unsigned)rnd() % 64;
        if (rnd() % 64 == 0)
            d = INT64_MIN;
        if (!d)
            continue;
        I num = (I)a * ((I)1 << shift), q = num / d, limit = (I)1 << 62;
        q -= num % d != 0 && (num < 0) != (d < 0);
        q = q >= limit ? limit : q <= -limit ? -limit : q;
        PtVsaWide p = pt_vsa_wide_mul((uint64_t)a, (uint64_t)d);
        if (pt_vsa_quotient(a, shift, d) != (int64_t)q || ((U)p.hi << 64 | p.lo) != (U)(uint64_t)a * (uint64_t)d)
            return 0;
    }
    if (pt_vsa_quotient((int64_t)1 << 40, 40, 1 << 16) != (int64_t)1 << 62) /* 2^64: saturates */
        return 0;
    /* A step of 2^62 + 1 loses its lowest bit on the way: not a power of two, though what is left is one. */
    PtVsaRho r = pt_vsa_tex_rho(0, 0, 0, ((int64_t)1 << 62) + 1, 0, 0, 0, 0, 0, 0);
    PtVsaRho e = pt_vsa_tex_rho(0, 0, 0, (int64_t)1 << 62, 0, 0, 0, 0, 0, 0);
    if (r.exact || r.log != 88 * 16384 || !e.exact || e.log != 88 * 16384)
        return 0;
    /* Scaling the steps by 2^k moves the logarithm by k exactly, also past 62 bits. */
    for (int k = 0; k < 40; k++) {
        PtVsaRho x = pt_vsa_tex_rho(0, 0, 0, 3 << 20, 5 << 20, 0, 7 << 20, 1 << 20, 0, 0);
        PtVsaRho y = pt_vsa_tex_rho(0, 0, 0, (int64_t)3 << (20 + k), (int64_t)5 << (20 + k), 0, (int64_t)7 << (20 + k),
                                    (int64_t)1 << (20 + k), 0, 0);
        if (y.log != x.log + k * 32768 || y.exact != x.exact)
            return 0;
    }
    return 1;
}
int main(int argc, char **argv) {
    long cases = argc > 1 ? atol(argv[1]) : 2000000, alike = 0, refused = 0, differ = 0, exact = 0, tiled = 0;
    if (!pt_vsa100_init(&v, ram, sizeof ram, 0, 0, 0, 0) || !wide())
        return 1;
    for (size_t i = 0; i < sizeof ram; i += 8) {
        uint64_t r = rnd();
        memcpy(ram + i, &r, 8);
    }
    for (long n = 0; n < cases; n++) {
        if (n % 16 == 0) {
            state(0, n >= cases / 2);
            state(1, n >= cases / 2);
        } else if (n >= cases / 2 && n % 4 == 2)
            tweak();
        int64_t stw[2][3], d[2][2][3];
        double fs[2][3], fd[2][2][3];
        int flat = rnd() % 3 == 0, power = rnd() % 4 == 0; /* a constant W; steps that are powers of two */
        for (unsigned u = 0; u < 2; u++) {
            double w = flat ? 1 : exp2(-12 * unit()) * (rnd() % 16 ? 1 : -1), s = (unit() - 0.5) * 4096,
                   t = (unit() - 0.5) * 4096, scale = exp2(10 * unit() - 5);
            stw[u][2] = (int64_t)(w * 4294967296.0);
            stw[u][0] = (int64_t)(s * w * 262144);
            stw[u][1] = (int64_t)(t * w * 262144);
            for (unsigned a = 0; a < 2; a++) {
                double ds = (unit() - 0.5) * 2 * scale, dt = (unit() - 0.5) * 2 * scale,
                       dw = flat ? 0 : (unit() - 0.5) * w / 64;
                d[u][a][2] = (int64_t)(dw * 4294967296.0);
                d[u][a][0] = (int64_t)((ds * w + s * dw) * 262144);
                d[u][a][1] = (int64_t)((dt * w + t * dw) * 262144);
                if (power) {
                    d[u][a][0] = a ? 0 : (int64_t)1 << (8 + rnd() % 22);
                    d[u][a][1] = a ? d[u][0][0] >> (rnd() % 3) : 0;
                    d[u][a][2] = 0;
                }
            }
            if (rnd() % 64 == 0)
                stw[u][2] = 0;
            if (rnd() % 64 == 0)
                memset(d[u], 0, sizeof d[u]);
            for (unsigned k = 0; k < 3; k++) {
                fs[u][k] = ldexp((double)stw[u][k], k == 2 ? -32 : -18);
                fd[u][0][k] = ldexp((double)d[u][0][k], k == 2 ? -32 : -18);
                fd[u][1][k] = ldexp((double)d[u][1][k], k == 2 ? -32 : -18);
            }
        }
        unsigned x = (unsigned)rnd() & 1023, y = (unsigned)rnd() & 1023;
        uint32_t iter = (uint32_t)rnd(), now = 0, old = 0, before = 0;
        int a = pt_vsa100_texture_sample(&v, stw, d, x, y, iter, &now);
        /* The old units read S and T as texels of LOD 0 with tbig too; the header counts 256 across it, eight texels
         * a step (Glide3's scale): they get the coordinates eight times over. */
        int64_t ostw[2][3], od[2][2][3];
        double ofs[2][3], ofd[2][2][3];
        memcpy(ostw, stw, sizeof ostw);
        memcpy(od, d, sizeof od);
        memcpy(ofs, fs, sizeof ofs);
        memcpy(ofd, fd, sizeof ofd);
        for (unsigned u = 0; u < 2; u++)
            if (v.texture.unit[u].lod & (1u << 30))
                for (unsigned k = 0; k < 2; k++) {
                    ostw[u][k] *= 8;
                    ofs[u][k] *= 8;
                    for (unsigned a2 = 0; a2 < 2; a2++) {
                        od[u][a2][k] *= 8;
                        ofd[u][a2][k] *= 8;
                    }
                }
        int b = pt_vsa100_texture_sample_old(&v, ofs, ofd, x, y, iter, &old);
        int c = pt_vsa100_texture_sample_before(&v, ostw, od, x, y, iter, &before);
        if (a != b || a != c || (a == 1 && (now != old || now != before))) {
            if (differ++ < 8)
                printf("case %ld: now %d %08x, before %d %08x, on doubles %d %08x; mode %08x lod %08x detail %08x "
                       "base %08x combine %08x; s %lld t %lld w %lld\n",
                       n, a, now, c, before, b, old, v.texture.unit[0].mode, v.texture.unit[0].lod,
                       v.texture.unit[0].detail, v.texture.unit[0].base[0], v.texture.unit[0].combine,
                       (long long)stw[0][0], (long long)stw[0][1], (long long)stw[0][2]);
        } else if (a == 1) {
            alike++;
            tiled += v.texture.unit[0].base[0] & 1;
        } else
            refused++;
        exact += power || !(d[0][0][0] | d[0][0][1] | d[0][1][0] | d[0][1][1]);
    }
    printf("vsa100-texmath: %ld samples, %ld alike (%ld from a tiled map), %ld refused alike, %ld differ; %ld with "
           "power-of-two steps\n",
           cases, alike, tiled, refused, differ, exact);
    if (differ || alike < cases / 4 || tiled < cases / 32)
        return 1;
    puts("vsa100-texmath: pass");
    return 0;
}
