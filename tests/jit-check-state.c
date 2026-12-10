/* SPDX-License-Identifier: GPL-2.0-or-later */
/* PT_CHECK's comparator must reject deliberate corruption of MSR, VSCR and VR before it can validate code.
 * Build: tools/build-perf.sh. */
#include "jit-test.h"

int main(void) {
    static const uint32_t msr_bits[] = {MSR_IR, MSR_DR, MSR_PR, MSR_EE};
    CPU a = {0}, b = {0};
    unsigned failures = diff(&a, &b, 0, 0) != 0, cases = 1;
    cr_set_field(&b, 1, 0);
    for (unsigned bit = 0; bit < 4; ++bit) {
        cr_set_field(&a, 1, 1u << bit);
        failures += !diff(&a, &b, 0, 0);
        ++cases;
    }
    memset(&b, 0, sizeof b);
    for (unsigned k = 0; k < 8; k++) {
        memset(&a, 0, sizeof a);
        if (k < 4)
            a.msr = msr_bits[k];
        else if (k < 6)
            a.vscr = k == 4 ? 1u : 0x10000u;
        else
            a.vr[k == 6 ? 0 : 31][k == 6 ? 0 : 15] = 1;
        if (!diff(&a, &b, 0, 0))
            failures++;
        cases++;
    }
    memset(&a, 0, sizeof a);
    uint64_t minus_zero = 1ull << 63;
    memcpy(&a.fpr[7], &minus_zero, sizeof minus_zero);
    failures += !diff(&a, &b, 0, 0);
    memset(&a, 0, sizeof a);
    a.reserve = b.reserve = 1;
    a.reserve_addr = 0x1234;
    b.reserve_addr = 0x5678;
    failures += !diff(&a, &b, 0, 0);
    uint8_t initial[4] = {1, 2, 3, 4}, jit[4] = {1, 2, 0xaa, 0xbb}, ref[4] = {1, 2, 0x99, 0xcc};
    failures += diff_store(0x1000, 0, 0x2000, 4, initial, ref, ref);
    failures += !diff_store(0x1000, 0, 0x2000, 4, initial, jit, ref);
    cases += 4;
    printf("JIT comparator: %u cases, %u failures (mismatch diagnostics expected)\n", cases, failures);
    return failures ? 1 : 0;
}
