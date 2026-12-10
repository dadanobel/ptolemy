/* SPDX-License-Identifier: GPL-2.0-or-later
 * The real JIT emitter's mtspr to IBAT0-3 and DBAT0-3 against interp_step: in real mode the JIT stores the word and
 * moves bgen and srgen exactly as the interpreter does (the same value: nothing; an IBAT, or a DBAT whose block is
 * past 512 KiB before or after: both move, and the published SR slots are taken back, which jit_run does after the
 * interpreter), on the 7447A without the extended length bits unless XBSEN was set. It
 * hands over, with nothing touched, what it did before: the MMU on, and a DBAT block of up to 512 KiB, whose pages
 * the interpreter lists for tlbie. */
#include "jit-test.h"
enum { MEMSZ = 1 << 16 };
static uint32_t bat_word(void) { /* an upper or a lower word: valid or not, blocks around 512 KiB, extended lengths */
    uint32_t r = rnd(), w = rnd() & 0xfffe0000u;
    static const uint32_t length[] = {0, 1, 2, 3, 4, 5, 7, 15, 0x7ff, 0x3ff, 0x400, 0x403, 0x404};
    w |= length[(r >> 4) % 13] << 2 | ((r >> 8) % 3 ? rnd() & 3 : 0);
    return r & 1 ? w : rnd();
}
/* As run1, with guest register g in its host register when the engine keeps it in one (r0-r12): loaded before the
 * instruction and stored after it, so that a clobbered one shows. */
static void run(uint32_t *code, uint32_t in, CPU *c, unsigned g) {
    memset(cmap, -1, sizeof cmap);
    memset(nmap, -1, sizeof nmap);
    cwr = 0;
    vflushed = 0;
    pthread_jit_write_protect_np(0);
    cp = code;
    E(0xa9bf7bfb);
    E(0xaa0003fb); /* stp x27, x30, [sp, #-16]!; mov x27, x0 */
    if (GMAP[g] >= 0)
        ldrw(GMAP[g], ENV, OGPR(g));
    exit_common = code + 4096;
    assert(tr(in, 0x2000) == 0);
    b_to(exit_common);
    cp = exit_common;
    if (GMAP[g] >= 0)
        strw(GMAP[g], ENV, OGPR(g));
    E(0xa8c17bfb);
    E(0xd65f03c0);
    pthread_jit_write_protect_np(1);
    __builtin___clear_cache((char *)code, (char *)(exit_common + 3));
    ((void (*)(CPU *))(void *)code)(c);
}
/* What an mtspr can change (the interpreter also counts the instruction). */
static int alike(const CPU *a, const CPU *b) {
    return !memcmp(a->gpr, b->gpr, sizeof a->gpr) && !memcmp(a->spr, b->spr, sizeof a->spr) &&
           !memcmp(a->sr, b->sr, sizeof a->sr) && !memcmp(a->tlbie_ea, b->tlbie_ea, sizeof a->tlbie_ea) &&
           a->msr == b->msr && a->xgen == b->xgen && a->bgen == b->bgen && a->srgen == b->srgen &&
           a->tlbie_n == b->tlbie_n && a->xbsen == b->xbsen && a->srgen_ok == b->srgen_ok && a->cgen == b->cgen;
}
int main(void) {
    uint32_t *code =
            mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    uint8_t *m = calloc(1, MEMSZ);
    assert(code != MAP_FAILED && m);
    unsigned same = 0, plain = 0, moved = 0, handed_mmu = 0, handed_small = 0, masked = 0;
    static CPU c, expected, before; /* static: the structure is large */
    for (unsigned n = 0; n < 400000; n++) {
        unsigned spr = 528 + rnd() % 16, s = rnd() % 31; /* r31's host register is the caller's to keep */
        uint32_t in = 31u << 26 | s << 21 | (spr & 31) << 16 | (spr >> 5) << 11 | 467u << 1;
        static const uint32_t pvr[] = {0x80030102, 0x80010201, 0x000c0209, 0x00080202};
        memset(&c, 0, sizeof c);
        c.sys = 2;
        c.pc = 0x1000;
        c.npreg = 1;
        c.preg[0].base = 0;
        c.preg[0].size = MEMSZ;
        c.preg[0].host = m;
        c.mem = m;
        wbe32(m + 0x1000, in);
        c.spr[287] = pvr[rnd() % 4];
        c.xbsen = rnd() & 1;
        for (unsigned r = 528; r < 544; r++)
            c.spr[r] = bat_word();
        for (unsigned r = 0; r < 32; r++)
            c.gpr[r] = rnd() % 4 ? bat_word() : c.spr[spr] ^ (rnd() % 3 ? 0 : 1u << (rnd() & 31)); /* often the same */
        c.msr = (rnd() % 8 ? 0 : (rnd() & 3) << 4) | (rnd() & MSR_EE); /* IR and DR: the MMU on in one case of 8 */
        c.bgen = rnd();
        c.srgen = rnd();
        c.tlbie_n = rnd() % 3;
        c.vs_ok = rnd() & 255;
        int mmu = !!(c.msr & (MSR_IR | MSR_DR));
        before = expected = c;
        if (!(c.msr & MSR_IR)) /* with IR on the fetch itself needs a mapping: the JIT hands over, nothing to compare */
            assert(interp_step(&expected) == 0 && expected.pc == 0x1004);
        jmsr = MSR_750;
        jsys = 2;
        kpr = 0;
        bat_xbl = ppc_7447a(&c);
        run(code, in, &c, s);
        if (c.jit_exit == X_INTERP) {
            c.jit_exit = 0;
            c.pc = before.pc;
            assert(!memcmp(&c, &before, sizeof c));
            /* only what the interpreter has more to do for: a list of pages, or the MMU on */
            int listed = !mmu && expected.tlbie_n != before.tlbie_n;
            assert(mmu || listed);
            handed_mmu += mmu;
            handed_small += listed;
            continue;
        }
        assert(!mmu && !c.jit_exit);
        if (!alike(&c, &expected)) {
            fprintf(stderr, "MISMATCH n=%u spr=%u value %08x pvr %08x xbsen %u: spr %08x/%08x bgen %u/%u srgen %u/%u "
                            "tlbie %u/%u\n",
                    n, spr, before.gpr[s], c.spr[287], before.xbsen, c.spr[spr], expected.spr[spr], c.bgen,
                    expected.bgen, c.srgen, expected.srgen, c.tlbie_n, expected.tlbie_n);
            return 1;
        }
        /* the slots the environment published are taken back with bgen, as jit_run does after the interpreter */
        assert(expected.tlbie_n == before.tlbie_n && c.vs_ok == (c.bgen != before.bgen ? 0 : before.vs_ok));
        same += c.spr[spr] == before.spr[spr];
        plain += c.spr[spr] != before.spr[spr] && c.bgen == before.bgen;
        moved += c.bgen != before.bgen;
        masked += c.spr[spr] != before.gpr[s];
    }
    printf("mtspr IBAT/DBAT in the JIT, real mode: %u the same value, %u stored, %u stored with bgen and srgen moved "
           "(%u without the extended length bits), bit-exact (registers, generations, tlbie list) vs interpreter; "
           "handed over untouched: %u with the MMU on, %u small DBAT blocks. PASS\n",
           same, plain, moved, masked, handed_mmu, handed_small);
    assert(same > 20000 && plain > 5000 && moved > 100000 && masked > 10000 && handed_mmu > 20000 &&
           handed_small > 10000);
    return 0;
}
