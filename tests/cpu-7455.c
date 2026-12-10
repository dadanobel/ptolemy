/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The 7455 profile (--cpu 7455): the 745x family's registers under the PVR that Mac OS 9's nanokernel knows. */
#include "ppc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static unsigned calls, naps, woken;
int sys_call(CPU *c) {
    (void)c;
    return (int)(++calls, 0);
}
static uint32_t irq_now(CPU *c, uint32_t ack) {
    (void)c, (void)ack;
    return woken;
}
static void nap(CPU *c) {
    (void)c;
    naps++;
    woken = 1; /* an interrupt arrives */
}
/* Mac OS 9's nanokernel idle task (ppc_idle_task_sc): its plug-in call waits for an interrupt; any other sc does not. */
static void idle_task(CPU *c) {
    setenv("PT_IDLE_CALLS", "128", 1); /* off by default (b6-c396); the waiting path is the one under test */
    static const uint32_t code[][2] = {{0x200, 0x3e806964}, {0x204, 0x62946c65}, {0x2c4, 0x3860000c},
                                       {0x2c8, 0x38800001}, {0x2cc, 0x3800002e}, {0x2d0, 0x44000002}};
    for (unsigned i = 0; i < 6; i++)
        wbe32(c->mem + code[i][0], code[i][1]);
    c->env_irq = irq_now;
    c->env_idle = nap;
    for (unsigned k = 0; k < 4; k++) { /* the idle task's call; with EE off, another selector, another loop */
        c->gpr[0] = 0x2e, c->gpr[3] = k == 2 ? 11 : 12, c->gpr[4] = 1;
        c->msr = k == 1 ? 0 : MSR_EE;
        wbe32(c->mem + 0x200, k == 3 ? 0x3e806965 : 0x3e806964);
        calls = naps = woken = 0;
        for (unsigned n = 0; n < 128; n++) { /* every 128th call waits */
            c->pc = 0x2d0;
            (void)interp_step(c);
        }
        assert(calls == 128 && naps == (k == 0) && c->pc == 0x2d4);
    }
    c->env_irq = NULL;
    c->env_idle = NULL;
    c->msr = 0;
}
static uint32_t spr_op(unsigned xo, unsigned r, unsigned spr) {
    return 31u << 26 | r << 21 | (spr & 31) << 16 | (spr >> 5) << 11 | xo << 1;
}
/* One instruction at 0x100 in supervisor state; returns 1 if it ran, 0 if it raised an exception. */
static int step(CPU *c, uint32_t in) {
    c->pc = 0x100;
    wbe32(c->mem + 0x100, in);
    (void)interp_step(c);
    return c->pc == 0x104;
}
static CPU *cpu(uint32_t pvr) {
    CPU *c = calloc(1, sizeof *c);
    assert(c);
    c->mem = calloc(1, 0x10000);
    assert(c->mem);
    c->preg[0] = (PRegion){0, 0x10000, c->mem, 0};
    c->npreg = 1;
    c->sys = 1;
    c->spr[287] = pvr;
    return c;
}
int main(void) {
    CPU *c = cpu(0x80010303);
    assert(ppc_has_vec(c) && ppc_7447a(c) && (ppc_msr_mask(c) & MSR_VEC));
    assert(step(c, spr_op(339, 3, 287)) && c->gpr[3] == 0x80010303); /* mfpvr */
    assert(ppc_bat_count(c) == 4);
    c->gpr[4] = HID0_HIGH_BAT;
    assert(step(c, spr_op(467, 4, 1008)) && ppc_bat_count(c) == 8); /* mtspr HID0: HIGH_BAT_EN */
    c->gpr[4] = 0x40001ffe;
    assert(step(c, spr_op(467, 4, 560)) && step(c, spr_op(339, 5, 560)) && c->gpr[5] == 0x40001ffe); /* IBAT4U */
    c->gpr[4] = 0x9f000000;
    c->gpr[5] = 1;
    assert(step(c, spr_op(467, 4, 1018)) && step(c, spr_op(339, 5, 1018)) && !c->gpr[5]); /* L3CR: the L3 stays off */
    assert(step(c, spr_op(339, 5, 1014))); /* MSSCR0 */
    /* The thermal assist unit, as Mac OS 9's CPU plug-in uses it: the threshold steps down until TIN. */
    unsigned found = 0;
    c->gpr[4] = 0x1fff << 1 | 1;
    assert(step(c, spr_op(467, 4, 1022))); /* THRM3: the longest sample interval, E */
    for (unsigned t = 127; t && !found; t--) {
        c->gpr[4] = t << 23 | 1; /* the threshold, V */
        assert(step(c, spr_op(467, 4, 1020)) && step(c, spr_op(339, 5, 1020)));
        assert(c->gpr[5] & 0x40000000 && (c->gpr[5] & 0x3fffffff) == c->gpr[4]); /* TIV at once, the rest as written */
        if (c->gpr[5] & 0x80000000)
            found = t;
    }
    assert(found == 39); /* the first threshold under 40 degrees */
    c->gpr[4] = 50u << 23 | 4 | 1; /* TID: TIN when the temperature is under the threshold */
    assert(step(c, spr_op(467, 4, 1021)) && step(c, spr_op(339, 5, 1021)) && c->gpr[5] >> 30 == 3);
    c->gpr[4] = 0xc0000000 | 20u << 23; /* V clear: no comparison, and TIN and TIV are not the guest's to write */
    assert(step(c, spr_op(467, 4, 1020)) && step(c, spr_op(339, 5, 1020)) && c->gpr[5] == 20u << 23);
    c->gpr[4] = 0;
    assert(step(c, spr_op(467, 4, 1022))); /* THRM3[E] clear: the unit is off */
    assert(step(c, spr_op(339, 5, 1021)) && c->gpr[5] == (50u << 23 | 4 | 1));
    CPU *g = cpu(0x000c0209); /* the 7400 has none of these */
    assert(ppc_has_vec(g) && !ppc_7447a(g));
    g->gpr[4] = 0x40001ffe;
    assert(step(g, spr_op(467, 4, 560)) && !g->spr[560]); /* a supervisor's write to an absent SPR does nothing */
    idle_task(c);
    puts("cpu-7455: ok");
    return 0;
}
