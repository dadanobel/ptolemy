/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Test real JIT init, not a replacement parser. No generated instruction is executed. */
/* Run by tools/build-perf.sh --run-unit; built with -Iepicycle. */
#include "jit-test.h"
int main(void) {
    uint32_t *code = calloc(1, 64u << 20);
    JC *cache = calloc(1, sizeof(JC) * (1u << 16));
    assert(code && cache);
    CPU c = {0};
    c.mem = calloc(1, 65536);
    assert(c.mem);
    c.msr = MSR_FP;
    jit_vm_buf = code;
    jit_vm_size = 64u << 20;
    jit_vm_jc = cache;
    unsetenv("PT_CHECK");
    unsetenv("PT_MAXBLK");
    unsetenv("PT_INTERP_BATCH");
    const char *names[] = {"PT_NOLINK", "PT_NOJC", "PT_FP_OLD", "PT_FMA_FAST"};
    const char *values[] = {NULL, "0", "1"};
    for (unsigned k = 0; k < 3; k++) {
        for (unsigned n = 0; n < 4; n++) {
            if (values[k])
                setenv(names[n], values[k], 1);
            else
                unsetenv(names[n]);
        }
        init(&c);
        int expected = k == 2;
        assert(!!nolink == expected && !!nojc == expected && !!fp_old == expected);
        assert(!!fma_fast == (k != 1)); /* an accepted fast path: on unless set to 0 */
    }
    /* The accepted fast paths: on by default with or without a window, the AltiVec ones on the G4s alone; NAME=0
     * switches one off, PT_CPU_FAST=0 all, and a name set explicitly wins over both. */
    const char *fast[] = {"PT_FMA_FAST",    "PT_FP_ROUND_FAST", "PT_FP_HOIST", "PT_FP_LAZY",      "PT_FP_MORE",
                          "PT_FPR_CACHE",   "PT_CR_FUSE",       "PT_FP_MOVES", "PT_FP_DIRECTED",  "PT_FP_MIXED",
                          "PT_FMA_DIRECT_S", "PT_VMX_NEON",     "PT_VMX_INT2", "PT_VMX_MHADD",    "PT_VMX_FP2"};
    const uint32_t pvr[] = {0x00080301, 0x000c0209, 0x80010303, 0x80030102, 0x00440000};
    unsetenv("PT_FP_OLD");
    unsetenv("PT_NOLINK");
    unsetenv("PT_NOJC");
    for (unsigned model = 0; model < 5; model++)
        for (unsigned mode = 0; mode < 6; mode++) {
            for (unsigned n = 0; n < 15; n++)
                unsetenv(fast[n]);
            unsetenv("PT_CPU_FAST");
            if (mode == 1 || mode == 4 || mode == 5)
                setenv("PT_CPU_FAST", "0", 1);
            if (mode == 2)
                setenv("PT_CPU_FAST", "1", 1);
            if (mode == 3)
                setenv("PT_FPR_CACHE", "0", 1);
            if (mode == 4)
                setenv("PT_FP_HOIST", "1", 1);
            if (mode == 5)
                setenv("PT_VMX_NEON", "1", 1);
            c.spr[287] = pvr[model];
            int enabled = mode == 0 || mode == 2 || mode == 3, g4 = model >= 1 && model <= 3;
            init(&c);
            assert(fma_fast == enabled && fp_lazy_enabled == enabled && fp_hoist_enabled == (enabled || mode == 4));
            assert(fp_round_fast == enabled && fp_more_enabled == enabled && fcache_enabled == (enabled && mode != 3));
            assert(!!cr_fuse == enabled && fp_directed_enabled == enabled);
            assert(!!fp_mixed == enabled && !!fma_single_direct == enabled && !!fp_moves_enabled == enabled);
            assert(vmx_neon_enabled == ((enabled && g4) || mode == 5));
            assert(vmx_int2_enabled == (enabled && g4) && vmx_mhadd_enabled == (enabled && g4));
            assert(vmx_fp2_enabled == (enabled && g4));
            if (model < 4) /* the 970 is another build's CPU */
                assert(!!(jmsr & MSR_VEC) == (model != 0));
        }
    puts("CPU config: defaults, 0/1 and PT_CPU_FAST through real init PASS");
    free(c.mem);
    free(cache);
    free(code);
    return 0;
}
