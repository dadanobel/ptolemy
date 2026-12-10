/* SPDX-License-Identifier: GPL-2.0-or-later
 * Shared by the JIT fixtures of tools/build-perf.sh: the engine (jit.c), rnd(), run1() and the native trampoline. */
#include "../epicycle/jit.c"
#include <assert.h>
#include <pthread.h>
int sys_call(CPU *c) {
    (void)c;
    abort();
}

/* A fixture starts from the paths the engine runs by default on the product's CPU (the 7447A), then sets what it
 * tests. */
__attribute__((constructor)) static void jit_test_paths(void) {
    fast_paths(0x80030102);
}

static uint64_t rng = 0x9e3779b97f4a7c15u; /* xorshift64 state; a fixture may seed it first */
static inline uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)rng;
}

/* Translate the one instruction `in` (next pc 0x2000) at code, between stp/mov and ldp/ret, and run it on c. */
static inline void run1(uint32_t *code, uint32_t in, CPU *c) {
    memset(cmap, -1, sizeof cmap);
    memset(nmap, -1, sizeof nmap);
    cwr = 0;
    vflushed = 0; /* a fresh block, as body() starts one */
    pthread_jit_write_protect_np(0);
    cp = code;
    E(0xa9bf7bfb);
    E(0xaa0003fb); /* stp x27, x30, [sp, #-16]!; mov x27, x0 */
    exit_common = code + 4096;
    int linked = nolink; /* no jump cache here: an operation that ends its block (fp_directed) leaves by exit_common */
    nolink = 1;
    assert(tr(in, 0x2000) == 0);
    nolink = linked;
    b_to(exit_common);
    cp = exit_common;
    E(0xa8c17bfb);
    E(0xd65f03c0);
    pthread_jit_write_protect_np(1);
    __builtin___clear_cache((char *)code, (char *)(exit_common + 2));
    ((void (*)(CPU *))(void *)code)(c);
}

/* The two lvsl byte orders, within ADRP reach of the generated code. */
static inline void fixture_lvsl_table(uint32_t *table) {
    assert(((uintptr_t)table & 15) == 0);
    lvsl_tab = table;
    uint8_t *bytes = (uint8_t *)table;
    for (unsigned i = 0; i < 16; i++) {
        bytes[i] = (uint8_t)i;
        bytes[16 + i] = (uint8_t)(15 - i);
    }
}

/* The engine's native trampoline at code, for enter(); leaves the JIT region writable. It preserves the host ABI:
 * x18 is macOS-reserved; the VM may use it, a native fixture must not. */
static inline void trampoline(uint32_t *code) {
    NPOOL = 8;
    memcpy(POOL, (int8_t[]){15, 19, 20, 21, 22, 23, 24, 25}, 8);
    pthread_jit_write_protect_np(0);
    cp = code;
    E(0xA9800000u | (unsigned)(-20 & 0x7f) << 15 | 30u << 10 | 31u << 5 | 29);
    for (unsigned i = 0; i < 5; i++)
        E(0xA9000000u | (2 + 2 * i) << 15 | (20 + 2 * i) << 10 | 31u << 5 | (19 + 2 * i));
    for (unsigned i = 0; i < 4; i++) /* stp d8, d9, [sp, #96] ... d14, d15: the JIT's FP save registers, the VR cache's */
        E(0x6D000000u | (12 + 2 * i) << 15 | (9 + 2 * i) << 10 | 31u << 5 | (8 + 2 * i));
    E(0xAA0003FBu);
    E(0xAA0103F1u);
    ldrx(MEM, ENV, OFF(vbase));
    load_guest();
    E(0xD61F0220u);
    exit_common = cp;
    store_guest();
    ldrw(0, ENV, OFF(jit_exit));
    for (unsigned i = 0; i < 5; i++)
        E(0xA9400000u | (2 + 2 * i) << 15 | (20 + 2 * i) << 10 | 31u << 5 | (19 + 2 * i));
    for (unsigned i = 0; i < 4; i++) /* ldp d8, d9, [sp, #96] ... d14, d15 */
        E(0x6D400000u | (12 + 2 * i) << 15 | (9 + 2 * i) << 10 | 31u << 5 | (8 + 2 * i));
    E(0xA8C00000u | 20u << 15 | 30u << 10 | 31u << 5 | 29);
    E(0xD65F03C0u);
    while ((uintptr_t)cp & 15)
        E(0xD503201Fu);
    fixture_lvsl_table(cp);
    cp += 8;
    assert(cp <= exit_common + 64); /* flush_all starts blocks at or after this boundary. */
    enter = (int (*)(CPU *, void *))(void *)code;
}
