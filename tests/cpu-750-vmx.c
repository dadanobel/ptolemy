/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A G3 (750) has no AltiVec: a vector instruction - a VR load, a vector op, a data-stream hint - is an illegal
 * instruction (program exception, SRR1 bit 12), so a program built with AltiVec in its plain code fails here as on the
 * hardware (ioquake3 kept its AltiVec in separate files for that reason). The 7447A raises "AltiVec unavailable"
 * (0xf20) with MSR[VEC] clear and runs it with VEC set; mtmsr cannot set VEC on the 750. The JIT translates vector code
 * only under MSR[VEC], so on the 750 it always comes here. */
#include "ppc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
int sys_call(CPU *c) {
    (void)c;
    abort();
}
static CPU c;
static uint32_t step(uint32_t pvr, uint32_t msr, uint32_t in) { /* real mode, supervisor; returns the next pc */
    c.spr[287] = pvr;
    c.sys = 1;
    c.msr = msr;
    c.pc = 0x100;
    c.gpr[4] = 0x200;
    c.gpr[5] = msr | MSR_VEC;
    wbe32(c.mem + 0x100, in);
    (void)interp_step(&c);
    return c.pc;
}
int main(void) {
    enum { G3 = 0x00083214, G4 = 0x80030101, MSR = 0x3000 }; /* FP, ME */
    c.mem = calloc(1, 0x10000);
    c.preg[0] = (PRegion){0, 0x10000, c.mem};
    c.npreg = 1;
    const uint32_t lvx = 31u << 26 | 1u << 21 | 4u << 11 | 103u << 1, vaddubm = 4u << 26 | 1u << 21 | 2u << 16 | 3u << 11,
                   dss = 31u << 26 | 822u << 1, mtmsr = 31u << 26 | 5u << 21 | 146u << 1;
    const uint32_t vector[] = {lvx, vaddubm, dss};
    for (unsigned i = 0; i < 3; i++) {
        assert(step(G3, MSR, vector[i]) == 0x700);
        assert(c.spr[SPR_SRR1] & 0x80000);
    }
    assert(step(G4, MSR, lvx) == 0xf20);
    assert(step(G4, MSR | MSR_VEC, lvx) == 0x104);
    assert(step(G3, MSR, mtmsr) == 0x104 && !(c.msr & MSR_VEC));
    puts("PASS: 750 - lvx, vaddubm and dss are illegal instructions and MSR[VEC] stays clear; 7447A - 0xf20, then runs");
    return 0;
}
