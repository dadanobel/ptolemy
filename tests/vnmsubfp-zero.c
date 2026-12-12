/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The sign of an exact zero from vmaddfp and vnmsubfp in the interpreter (epicycle/altivec.c), built as the engine
 * is (-O2): a * c + b = +0 when the two cancel (round to nearest), and vnmsubfp's -(a * c - b) = -0 - not the +0 of
 * b - a * c, which a compiler that folds the negation into the fused operation computes. */
#include "ppc.h"
#include <stdio.h>
#include <stdlib.h>
int ppc_ld(CPU *c, uint32_t a, int n, uint64_t *v) {
    (void)c, (void)a, (void)n, (void)v;
    abort();
}
int ppc_st(CPU *c, uint32_t a, int n, uint64_t v) {
    (void)c, (void)a, (void)n, (void)v;
    abort();
}
void ppc_exception(CPU *c, uint32_t v, uint32_t p, uint32_t b) {
    (void)c, (void)v, (void)p, (void)b;
    abort();
}
static uint32_t bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
int main(void) {
    /* a, c, b and the results of vmaddfp (a * c + b) and vnmsubfp (-(a * c - b)) */
    static const struct {
        float a, c, b;
        uint32_t madd, nmsub;
    } cases[4] = {{2, 3, 6, 0x41400000, 0x80000000},   /* 12; -(6 - 6) = -0 */
                  {-2, 3, -6, 0xc1400000, 0x80000000}, /* -12; -(-6 + 6) = -0 */
                  {2, 3, -6, 0x00000000, 0xc1400000},  /* 6 - 6 = +0; -12 */
                  {0.f, 5, 0.f, 0x00000000, 0x80000000}};
    static CPU c;
    c.spr[287] = 0x80030102;
    for (unsigned op = 46; op < 48; op++) {
        for (unsigned i = 0; i < 4; i++) {
            wbe32(c.vr[1] + 4 * i, bits(cases[i].a));
            wbe32(c.vr[2] + 4 * i, bits(cases[i].b));
            wbe32(c.vr[3] + 4 * i, bits(cases[i].c));
        }
        if (ppc_altivec(&c, 4u << 26 | 0 << 21 | 1 << 16 | 2 << 11 | 3 << 6 | op) != 1)
            return 2;
        for (unsigned i = 0; i < 4; i++) {
            uint32_t got = be32(c.vr[0] + 4 * i), want = op == 46 ? cases[i].madd : cases[i].nmsub;
            if (got != want) {
                printf("%s lane %u: %08x, expected %08x\n", op == 46 ? "vmaddfp" : "vnmsubfp", i, got, want);
                return 1;
            }
        }
    }
    puts("vnmsubfp-zero: pass");
    return 0;
}
