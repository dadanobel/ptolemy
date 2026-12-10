/* SPDX-License-Identifier: GPL-2.0-or-later
 * NaN operands and invalid operations in the JIT (fp_nan_in, fp_invalid, the NaN path of fcmpu/fcmpo) against
 * interp_step, bit for bit (FPRs, the whole FPSCR, the CR field): fadd fsub fmul fdiv fmadd fmsub fnmadd fnmsub, single
 * and double, with quiet and signalling NaNs (payloads that a single drops, too), infinities, zeros and denormals.
 * With RN = 0 and the enables zero, a NaN operand, Inf - Inf, Inf * 0, 0 / 0, Inf / Inf and a compare with a NaN stay
 * in the JIT (MacBench's FP test: 2.7M exits to the interpreter per 5 s before); the JIT may hand over only what it
 * did before (overflow, tiny double products and quotients, a single operation with an operand that is no single...),
 * leaving everything untouched. */
#include "jit-test.h"
#include <math.h>
enum {
    MEMSZ = 1 << 16,
    VXBITS = 0x01f80700
};
static uint64_t special(void) {
    uint32_t r = rnd();
    uint64_t sign = (uint64_t)(r & 1) << 63, pay = (uint64_t)rnd() << 32 | rnd();
    switch (r >> 1 & 15) {
    case 0:
    case 1: /* quiet NaN, any payload */
        return sign | 0x7FF8000000000000ull | (pay & 0x7FFFFFFFFFFFFull);
    case 2: /* quiet NaN that a single keeps */
        return sign | 0x7FF8000000000000ull | (pay & 0x7FFFFE0000000ull);
    case 3: /* signalling NaN */
        return sign | 0x7FF0000000000000ull | ((pay & 0x7FFFFFFFFFFFFull) | 1u << (r >> 8 & 15));
    case 4: /* signalling NaN with a single's payload */
        return sign | 0x7FF0000000000000ull | ((pay & 0x7FFFFE0000000ull) | 1ull << 30);
    case 5:
    case 6:
        return sign | 0x7FF0000000000000ull; /* infinity */
    case 7:
    case 8:
        return sign; /* zero */
    case 9:
        return sign | (pay & 0xFFFFFFFFFFFFFull); /* denormal */
    case 10: { /* a single */
        float f = (float)((double)(int32_t)rnd() / 4096.0);
        double v = f;
        uint64_t b;
        memcpy(&b, &v, 8);
        return b;
    }
    default: { /* an ordinary double */
        double v = (double)(int32_t)rnd() / 65536.0 * 1.000001;
        uint64_t b;
        memcpy(&b, &v, 8);
        return b;
    }
    }
}
static int isnan_b(uint64_t b) {
    return (b & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (b & 0xFFFFFFFFFFFFFull);
}
static int single_b(uint64_t b) { /* a single exactly (as the JIT's single operations test their inputs) */
    double v;
    memcpy(&v, &b, 8);
    return isnan_b(b) || (double)(float)v == v;
}
int main(void) {
    rng = 0x3c6ef372fe94f82bu;
    uint32_t *code =
            mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    uint8_t *m = calloc(1, MEMSZ);
    assert(code != MAP_FAILED && m);
    static const unsigned XO[8] = {18, 20, 21, 25, 28, 29, 30, 31};
    unsigned fast = 0, handed = 0, nan_in = 0, invalid = 0, cmp_nan = 0;
    fma_fast = 1;
    fp_round_fast = 1;
    for (unsigned n = 0; n < 3000000; n++) {
        unsigned d = rnd() & 31, a = rnd() & 31, b = rnd() & 31, k = rnd() & 31, sgl = rnd() & 1, xo5 = XO[rnd() & 7];
        int cmp = rnd() % 6 == 0, ordered = rnd() & 1;
        uint32_t in;
        if (cmp) {
            d = (1 + rnd() % 7) << 2; /* CR1..CR7: the JIT keeps CR0 in a host register, which run1 does not store */
            in = 63u << 26 | d << 21 | a << 16 | b << 11 | (ordered ? 32u : 0u) << 1;
        } else
            in = (sgl ? 59u : 63u) << 26 | d << 21 | a << 16 | b << 11 | k << 6 | xo5 << 1;
        CPU c = {0};
        c.msr = MSR_FP;
        c.pc = 0x1000;
        c.npreg = 1;
        c.preg[0].base = 0;
        c.preg[0].size = MEMSZ;
        c.preg[0].host = m;
        for (int i = 0; i < 16; i++)
            c.crtab[i] = cr_make(i >> 3 & 1, i >> 2 & 1, i >> 1 & 1, i & 1);
        wbe32(m + 0x1000, in);
        for (unsigned r = 0; r < 32; r++) {
            uint64_t v = special();
            memcpy(&c.fpr[r], &v, 8);
        }
        uint32_t f = rnd() & ~(0x60000000u | 0xfbu); /* sticky bits, FR, FI, FPRF, NI; RN nearest */
        if (rnd() % 16 == 0)
            f |= 1u << (rnd() % 8 == 2 ? 3 : rnd() % 8); /* an enable or RN in one case of 16 */
        if (rnd() & 1)
            f &= ~(uint32_t)VXBITS;
        if (f & VXBITS)
            f |= 1u << 29;
        if ((f >> 29 & 1 && f & 0x80) || (f >> 28 & 1 && f & 0x40) || (f >> 27 & 1 && f & 0x20) ||
            (f >> 26 & 1 && f & 0x10) || (f >> 25 & 1 && f & 0x08))
            f |= 1u << 30;
        c.fpscr = f;
        CPU expected = c;
        assert(interp_step(&expected) == 0 && expected.pc == 0x1004);
        jmsr = MSR_750 | MSR_FP;
        jsys = 0;
        CPU before = c;
        run1(code, in, &c);
        uint64_t A, B, C;
        memcpy(&A, &before.fpr[a], 8);
        memcpy(&B, &before.fpr[b], 8);
        memcpy(&C, &before.fpr[k], 8);
        int uB = cmp || xo5 != 25, uC = !cmp && (xo5 == 25 || xo5 >= 28);
        int anynan = isnan_b(A) || (uB && isnan_b(B)) || (uC && isnan_b(C));
        double fa, fb, fc;
        memcpy(&fa, &A, 8);
        memcpy(&fb, &B, 8);
        memcpy(&fc, &C, 8);
        int inv = 0;
        if (!cmp && !anynan) {
            if (xo5 == 21 || xo5 == 20)
                inv = isinf(fa) && isinf(fb) && (signbit(fa) != signbit(fb)) == (xo5 == 21);
            else if (xo5 == 25)
                inv = (isinf(fa) && fc == 0) || (fa == 0 && isinf(fc));
            else if (xo5 == 18)
                inv = (isinf(fa) && isinf(fb)) || (fa == 0 && fb == 0);
            else {
                double y = xo5 & 1 ? fb : -fb;
                inv = (isinf(fa) && fc == 0) || (fa == 0 && isinf(fc)) ||
                      ((isinf(fa) || isinf(fc)) && isinf(fb) && (signbit(fa) ^ signbit(fc)) != (int)signbit(y));
            }
        }
        int plain = !(before.fpscr & 0xfb); /* RN = 0, enables zero */
        int singles = !sgl || (single_b(A) && (!uB || single_b(B)) && (!uC || single_b(C)));
        int must_stay = plain && (anynan || (inv && singles));
        if (c.jit_exit == X_INTERP) {
            if (must_stay || memcmp(c.fpr, before.fpr, sizeof c.fpr) || c.fpscr != before.fpscr) {
                fprintf(stderr, "HANDED n=%u in=%08x a=%016llx b=%016llx c=%016llx fpscr %08x (must stay %d)\n", n,
                        in, (unsigned long long)A, (unsigned long long)B, (unsigned long long)C, before.fpscr,
                        must_stay);
                return 1;
            }
            handed++;
            continue;
        }
        if (memcmp(c.fpr, expected.fpr, sizeof c.fpr) || c.fpscr != expected.fpscr ||
            (cmp && memcmp(c.cr, expected.cr, sizeof c.cr))) {
            uint64_t got, want;
            memcpy(&got, &c.fpr[d & 31], 8);
            memcpy(&want, &expected.fpr[d & 31], 8);
            fprintf(stderr,
                    "MISMATCH n=%u in=%08x a=%016llx b=%016llx c=%016llx fpscr %08x jit %016llx/%08x/%x interp "
                    "%016llx/%08x/%x\n",
                    n, in, (unsigned long long)A, (unsigned long long)B, (unsigned long long)C, before.fpscr,
                    (unsigned long long)got, c.fpscr, cr_get(&c), (unsigned long long)want, expected.fpscr,
                    cr_get(&expected));
            return 1;
        }
        fast++;
        nan_in += !cmp && anynan;
        invalid += inv;
        cmp_nan += cmp && anynan;
    }
    assert(nan_in > 300000 && invalid > 20000 && cmp_nan > 100000);
    printf("fp-special: %u in the JIT (%u with a NaN operand, %u invalid operations, %u compares with a NaN), bit-exact "
           "(FPR + FPSCR + CR) vs interpreter; %u handed over untouched. PASS\n",
           fast, nan_in, invalid, cmp_nan, handed);
    return 0;
}
