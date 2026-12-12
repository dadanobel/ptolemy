/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "jit-test.h"

static uint32_t memory[4096], wrote;
static unsigned writes;
static int (*host_entry)(CPU *, void *);
static uint32_t *host_code;

/* Replace only the privileged VM entry/exit with the host ABI. */
static int host_mtdec(CPU *c, void *block) {
    assert(block && c->pc == 0x1000);
    return host_entry(c, host_code);
}

static uint32_t clock_spr(CPU *c, int spr, int wr, uint32_t value) {
    assert(spr == SPR_DEC && wr && c->pc == 0x1004);
    wrote = value;
    writes++;
    c->irq = 1;
    return 0;
}
static uint32_t clock_irq(CPU *c, uint32_t ack) {
    if (ack & PEND_DEC)
        c->halted = 1;
    return PEND_DEC;
}
int main(void) {
    CPU c = {0};
    c.mem = (uint8_t *)memory;
    c.npreg = 1;
    c.preg[0] = (PRegion){.base = 0, .size = sizeof memory, .host = c.mem};
    c.pc = 0x1000;
    c.sys = 2;
    c.msr = MSR_EE;
    c.gpr[17] = 0xffffffff;
    c.env_spr = clock_spr;
    c.env_irq = clock_irq;
    wbe32(c.mem + c.pc, 0x7e3603a6); /* mtdec r17, as in the OS 9 kernel */
    uint32_t *code = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    assert(code != MAP_FAILED);
    trampoline(code);
    host_code = cp;
    host_entry = enter;
    jsys = 2;
    memset(cmap, -1, sizeof cmap);
    memset(nmap, -1, sizeof nmap);
    assert(tr(be32(c.mem + c.pc), c.pc) == 1);
    __builtin___clear_cache((char *)code, (char *)cp);
    pthread_jit_write_protect_np(1);
    jit_vm_size = 1 << 20;
    jit_vm_buf = calloc(1, jit_vm_size);
    jit_vm_cm = cm_store;
    jit_vm_jc = jc_store;
    jit_vm_enter = host_mtdec;
    assert(jit_vm_buf);
    jit_run(&c);
    free(jit_vm_buf);
    jit_vm_buf = NULL;
    assert(writes == 1 && wrote == UINT32_MAX && c.spr[SPR_SRR0] == 0x1004 && c.pc == 0x900);
    assert(st_exit[X_MTDEC] == 1 && st_exit[X_INTERP] == 0);

    jsys = 2;
    kpr = 0;
    jmsr = MSR_750;
    memset(&c, 0, sizeof c);
    c.gpr[17] = MSR_EE;
    run1(code, 0x7e200124, &c); /* mtmsr r17: enable EE with no outstanding interrupt */
    assert(c.msr == MSR_EE && !c.irq && !c.jit_exit);
    c.msr = 0;
    c.pend_masked = 1;
    run1(code, 0x7e200124, &c);
    assert(c.msr == MSR_EE && c.irq && c.pc == 0x2004 && c.jit_exit == X_MODE);
    memset(&c, 0, sizeof c);
    c.gpr[17] = MSR_POW;
    run1(code, 0x7e200124, &c);
    assert(c.msr == MSR_POW && c.irq && c.jit_exit == X_MODE);

    memset(&c, 0, sizeof c);
    c.gpr[17] = MSR_PR | MSR_IR | MSR_DR;
    run1(code, 0x7e200124, &c);
    assert(c.msr == c.gpr[17] && c.pc == 0x2004 && c.irq && c.jit_exit == X_MODE);
    memset(&c, 0, sizeof c);
    jit_vm_buf = code;
    c.tb_a = 1000;
    c.dec_w = 9;
    c.dec_tbw = 1000;
    c.gpr[17] = 0xbad;
    run1(code, 0x7e3602a6, &c); /* mfdec r17: a gated TB cannot time the decrementer */
    assert(c.jit_exit == X_INTERP && c.pc == 0x2000 && c.gpr[17] == 0xbad);
    c.jit_exit = 0;
    c.tb_m = UINT64_C(1) << 32;
    uint64_t before, after;
    __asm__ volatile("mrs %0,cntvct_el0" : "=r"(before));
    run1(code, 0x7e3602a6, &c);
    __asm__ volatile("mrs %0,cntvct_el0" : "=r"(after));
    uint32_t count = c.dec_w - c.gpr[17];
    assert(!c.jit_exit && count - (uint32_t)before <= after - before);
    kpr = 1;
    assert(tr(0x7e3603a6, 0x2000) < 0 && tr(0x7e200124, 0x2000) < 0 && tr(0x7e3602a6, 0x2000) < 0);
    puts("PASS: native mtdec dispatch, interrupt at successor PC, mtmsr EE/POW, gated TB and user privilege");
    return 0;
}
