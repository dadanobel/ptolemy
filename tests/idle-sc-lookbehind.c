/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The OS 9 scheduler hint may read two instruction pages without touching either. */
#include "ppc.h"
#include <assert.h>
#include <stdio.h>

enum { PC = 0x20002040, PREV = 0x9000, CUR = 0x4000, PTE1 = 64, PTE2 = 128 };
static CPU c, saved_cpu;
static uint8_t ram[65536], saved_ram[sizeof ram];
static unsigned calls, naps, pending;
int sys_call(CPU *cpu) {
    ++calls;
    ppc_exception(cpu, 0xc00, cpu->pc, 0); /* product handler */
    return 0;
}
static uint32_t irq(CPU *cpu, uint32_t ack) {
    (void)cpu;
    (void)ack;
    return pending;
}
static void nap(CPU *cpu) {
    (void)cpu;
    ++naps;
    pending = PEND_EXT;
}
static void setup(int le) {
    static const uint32_t delta[] = {0xd0, 0xcc, 12, 8, 4, 0};
    static const uint32_t ops[] = {0x3e806964, 0x62946c65, 0x3860000c, 0x38800001, 0x3800002e, 0x44000002};
    memset(&c, 0, sizeof c);
    memset(ram, 0, sizeof ram);
    calls = naps = pending = 0;
    c.npreg = 1;
    c.preg[0] = (PRegion){0, sizeof ram, ram, 0};
    c.mem = ram;
    c.sys = 2;
    c.env_irq = irq;
    c.env_idle = nap;
    c.spr[287] = 0x80010303;
    c.spr[SPR_DAR] = 0xabc001;
    c.spr[SPR_DSISR] = 0xabc002;
    c.pc = PC;
    c.msr = MSR_EE | MSR_IR | (le ? MSR_LE : 0);
    c.gpr[0] = 46;
    c.gpr[3] = 12;
    wbe32(ram + PTE1, 0x80000000); /* VSID=API=0, primary hash */
    wbe32(ram + PTE2, 0x80000000);
    wbe32(ram + PTE1 + 4, PREV | 2);
    wbe32(ram + PTE2 + 4, CUR | 2);
    for (unsigned i = 0; i < sizeof ops / sizeof ops[0]; ++i) {
        uint32_t ea = PC - delta[i], ra = ((ea >> 12 & 1) ? PREV : CUR) | (ea & 4095);
        wbe32(ram + (ra ^ (le ? 4 : 0)), ops[i]);
    }
}
static void probe(int found) {
    memcpy(&saved_cpu, &c, sizeof c);
    memcpy(saved_ram, ram, sizeof ram);
    assert(ppc_idle_task_sc(&c, PC) == found);
    assert(!memcmp(&c, &saved_cpu, sizeof c));
    assert(!memcmp(ram, saved_ram, sizeof ram));
}
static void sc(unsigned waits) {
    uint32_t old = c.msr;
    assert(interp_step(&c) == 0);
    assert(calls == 1 && naps == waits && c.pc == 0xc00);
    assert(c.spr[SPR_SRR0] == PC + 4 && c.spr[SPR_SRR1] == old);
    assert(c.spr[SPR_DAR] == 0xabc001 && c.spr[SPR_DSISR] == 0xabc002);
}

int main(int argc, char **argv) {
    const char *group = argc == 2 ? argv[1] : "all";
    int all = !strcmp(group, "all"), hash = all || !strcmp(group, "hash"),
        edge = all || !strcmp(group, "edge"), tlb = all || !strcmp(group, "tlb");
    if (argc > 2 || !(hash || edge || tlb))
        return 2;
    assert(setenv("PT_IDLE_CALLS", "1", 1) == 0);
    if (edge) {
        setup(0);
        c.msr = MSR_EE;
        c.preg[0] = (PRegion){PC & ~4095u, 4096, ram + CUR, 0};
        probe(0); /* current sc readable in real mode, previous page absent */
        sc(0);
    }
    for (int le = 0; hash && le <= 1; ++le) {
        setup(le);
        probe(1);
        sc(1); /* only the actual current-page instruction fetch sets R */
        assert(be32(ram + PTE1 + 4) == (PREV | 2) && be32(ram + PTE2 + 4) == (CUR | 0x102));
    }
    for (unsigned k = 0; edge && k < 4; ++k) {
        setup(0);
        if (k == 0) wbe32(ram + PTE1, 0);                     /* unmapped */
        if (k == 1) wbe32(ram + PTE1 + 4, 0x80000 | 2);       /* not RAM/ROM */
        if (k == 2) wbe32(ram + PTE1 + 4, PREV | 8 | 2);       /* guarded */
        if (k == 3) {
            c.sr[2] = 0x40000000;                              /* supervisor key 1, PP=0 */
            wbe32(ram + PTE1 + 4, PREV);
        }
        probe(0);
        sc(0);
        assert(be32(ram + PTE2 + 4) == (CUR | 0x102));
        /* A real fetch at the failing address must still deliver its exception. */
        c.msr = MSR_EE | MSR_IR;
        uint32_t word;
        assert(ppc_ifetch(&c, PC - 0xd0, &word) == 1);
        assert(c.pc == (k == 1 ? 0x200u : 0x400u) && c.spr[SPR_SRR0] == PC - 0xd0);
    }
    for (unsigned hit = 0; tlb && hit <= 1; ++hit) {
        setup(0);
        c.spr[1008] = HID0_STEN;
        c.tlb[1][2] = (PtPpcTlb){0, 0x1000, PREV | 2, hit};
        c.tlb[1][4] = (PtPpcTlb){0, 0x2000, CUR | 2, 1};
        probe((int)hit);
        sc(hit);
        assert(c.tlb_lru[1][1] == 0 && c.tlb_lru[1][2] == 1);
    }
    puts("idle-sc-lookbehind: ok");
    return 0;
}
