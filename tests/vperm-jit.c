/* SPDX-License-Identifier: GPL-2.0-or-later
 * Execute translated vperm with canonical, reversed and spilled VRs. The oracle reads
 * the two concatenated guest vectors from the pre-instruction state (AltiVec PEM). */
#include "jit-test.h"

enum { START = 0x1000, STOP = 0x3000, MEMORY = 0x4000, REPEATS = 64 };
static CPU cpu;
static uint8_t memory[MEMORY];
static uint8_t expected[32][16];
static unsigned count;

static void emit_guest(uint32_t insn) {
    wbe32(memory + START + 4 * count++, insn);
}

static uint32_t vperm(unsigned d, unsigned a, unsigned b, unsigned c) {
    return 4u << 26 | d << 21 | a << 16 | b << 11 | c << 6 | 43;
}

static void keep(unsigned v) {
    emit_guest(4u << 26 | v << 21 | v << 16 | v << 11 | 0x484); /* vor v,v,v */
}

static uint32_t *compile(int cache) {
    emit_guest(0x48000000u | (STOP - (START + 4 * count)));
    cpu.pc = START;
    pthread_jit_write_protect_np(0);
    flush_all();
    vrc_enabled = cache;
    uint32_t *entry = block(&cpu);
    assert(entry && nblk == 1 && rc_on == cache);
    __builtin___clear_cache((char *)entry, (char *)cp);
    pthread_jit_write_protect_np(1);
    return entry;
}

static void execute(uint32_t *entry) {
    cpu.pc = START;
    int why = enter(&cpu, entry);
    assert((why == X_LINK || why == X_LOOKUP) && cpu.pc == STOP);
}

static void check_vperm(int mode, unsigned d, unsigned a, unsigned b, unsigned c) {
    count = 0;
    if (mode == 2) {
        /* Keep 28 other VRs hotter than v28..31 so the tested operands spill. */
        for (unsigned v = 0; v < 28; v++) {
            keep(v);
            keep(v);
        }
    } else {
        keep(0);
    }
    unsigned index = count;
    emit_guest(vperm(d, a, b, c));
    uint32_t *code = compile(mode != 0);
    if (mode)
        assert((rmap[a] < 0) == (mode == 2));
    unsigned tables = 0;
    for (unsigned i = imap[index]; i < imap[index + 1]; i++) {
        /* Only the guest permutation uses v2 as its selector. Spill reversals use v15. */
        if ((code[i] & 0xffff9c00u) == 0x4e020000u) {
            assert(((code[i] >> 13) & 3u) == (mode != 0 || a != b));
            tables++;
        }
    }
    assert(tables == 1);
    for (unsigned phase = 0; phase < 256; phase++) {
        for (unsigned v = 0; v < 32; v++)
            for (unsigned k = 0; k < 16; k++)
                cpu.vr[v][k] = (uint8_t)(31 * v + 13 * k + phase);
        for (unsigned k = 0; k < 16; k++)
            cpu.vr[c][k] = (uint8_t)(phase + 37 * k);
        memcpy(expected, cpu.vr, sizeof expected);
        for (unsigned k = 0; k < 16; k++) {
            unsigned sel = cpu.vr[c][k] & 31;
            expected[d][k] = cpu.vr[sel < 16 ? a : b][sel & 15];
        }
        cpu.vscr = 0x10001;
        execute(code);
        for (unsigned v = 0; v < 32; v++)
            for (unsigned k = 0; k < 16; k++)
                if (cpu.vr[v][k] != expected[v][k]) {
                    fprintf(stderr, "layout=%d vperm %u,%u,%u,%u phase=%u v%u[%u]: %02x expected %02x\n",
                            mode, d, a, b, c, phase, v, k, cpu.vr[v][k], expected[v][k]);
                    abort();
                }
        assert(cpu.vscr == 0x10001);
    }
}

static void bench(int cache, unsigned streams) {
    count = 0;
    for (unsigned i = 0; i < REPEATS; i++) {
        unsigned v = 4 + i % streams;
        emit_guest(vperm(v, v, v, 12));
    }
    uint32_t *code = compile(cache);
    for (unsigned i = 0; i < 16; i++) {
        for (unsigned v = 4; v < 4 + streams; v++)
            cpu.vr[v][i] = (uint8_t)(11 * i + v);
        cpu.vr[12][i] = (uint8_t)(0xe0 + (i + 1) % 16);
    }
    for (int i = 0; i < 2000; i++)
        execute(code);
    uint64_t start = jit_now();
    unsigned rounds = 600000 * streams * (cache ? 3 : 1);
    for (unsigned i = 0; i < rounds; i++)
        execute(code);
    uint64_t elapsed = jit_now() - start;
    for (unsigned v = 4; v < 4 + streams; v++)
        for (unsigned i = 0; i < 16; i++)
            assert(cpu.vr[v][i] == 11 * i + v);
    /* Second instruction has warm registers and no block entry or exit code. */
    printf("%s-%u\t%u\t%.4f\n", cache ? "reversed" : "canonical", streams,
           (unsigned)(imap[2] - imap[1]), (double)elapsed / (rounds * REPEATS));
}

int main(int argc, char **argv) {
    uint32_t *code = mmap(NULL, 1 << 22, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    assert(code != MAP_FAILED);
    trampoline(code);
    /* r_plan loads its byte-reversal table from the JIT mapping. */
    lvsl_tab = code + 256;
    for (unsigned i = 0; i < 16; i++) {
        ((uint8_t *)lvsl_tab)[i] = (uint8_t)i;
        ((uint8_t *)lvsl_tab)[16 + i] = (uint8_t)(15 - i);
    }
    code0 = lvsl_tab + 8;
    buf = code;
    bufend = code + (1 << 20);
    jmsr = MSR_750 | MSR_FP | MSR_VEC;
    vm_vec = MSR_VEC;
    maxblk = 128;
    fcache_enabled = vmx_neon_enabled = vmx_int2_enabled = 1;
    cpu.mem = cpu.vbase = memory;
    cpu.msr = MSR_FP | MSR_VEC;
    cpu.spr[287] = 0x80030000u;
    cpu.jit_jc = jc;
    cpu.npreg = 1;
    cpu.preg[0] = (PRegion){0, MEMORY, memory, 0};
    if (argc == 2 && !strcmp(argv[1], "bench")) {
        for (unsigned streams = 1; streams <= 4; streams *= 4) {
            bench(0, streams);
            bench(1, streams);
        }
        return 0;
    }
    /* Restricted-growth labels enumerate the 15 distinct alias partitions of D,A,B,C. */
    for (int mode = 0; mode < 3; mode++)
        for (unsigned a = 0; a <= 1; a++)
            for (unsigned b = 0; b <= a + 1; b++)
                for (unsigned c = 0; c <= (a > b ? a : b) + 1; c++)
                    check_vperm(mode, 28, 28 + a, 28 + b, 28 + c);
    puts("vperm: 15 alias partitions x 256 selectors per lane x 3 register layouts passed");
    return 0;
}
