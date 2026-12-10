/* SPDX-License-Identifier: GPL-2.0-or-later
 * fmul (double) with results at the bottom of the double range - below 2^-959, denormals, zeros from nonzero
 * factors, the boundary 2^-1022 from both sides, exact products of short mantissas - stays in the JIT (fp_tiny_mul)
 * and must agree with interp_step on the FPR and the whole FPSCR (FI, FR, UX, FX, XX, FPRF), bit for bit. MathLib's
 * exp and pow in Mac OS 9 (MacBench's FP test) multiply into denormals. Products below 2^-1471 may still go to the
 * interpreter, untouched. */
#include "jit-test.h"
#include <math.h>
enum {
    MEMSZ = 1 << 16
};
static double factor(int e) { /* 2^e times a mantissa: full, short (exact products), or the edge of a binade */
    uint32_t r = rnd();
    double m;
    switch (r & 3) {
    case 0:
        m = 1.0 + (double)((uint64_t)rnd() << 20 ^ rnd()) * 0x1p-52;
        break;
    case 1:
        m = 1.0 + (double)(rnd() & 0xff) * 0x1p-8;
        break;
    case 2:
        m = 2.0 - 0x1p-52 * (double)(1 + (rnd() & 3));
        break;
    default:
        m = 1.0 + (double)(rnd() & 0xffffff) * 0x1p-24;
    }
    return ldexp(r & 4 ? -m : m, e);
}
int main(void) {
    rng = 0x510e527fade682d1u;
    uint32_t *code =
            mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    uint8_t *mem = calloc(1, MEMSZ);
    assert(code != MAP_FAILED && mem);
    unsigned jit = 0, interp = 0, denorm = 0, zero = 0, ux = 0;
    fp_round_fast = 1;
    for (unsigned n = 0; n < 1000000; n++) {
        unsigned d = rnd() & 31, a = rnd() & 31, k = rnd() & 31;
        uint32_t in = 63u << 26 | d << 21 | a << 16 | k << 6 | 25u << 1;
        CPU c = {0};
        c.msr = MSR_FP;
        c.pc = 0x1000;
        c.npreg = 1;
        c.preg[0].base = 0;
        c.preg[0].size = MEMSZ;
        c.preg[0].host = mem;
        wbe32(mem + 0x1000, in);
        int sum = -900 - (int)(rnd() % 220); /* the product's exponent: -900 .. -1119 */
        int ea = (int)(rnd() % 1200) - 1070;
        if (sum - ea < -1074 || sum - ea > 1023)
            ea = sum / 2;
        for (unsigned r = 0; r < 32; r++)
            c.fpr[r] = rnd() & 1 ? factor(ea) : factor(sum - ea);
        if (rnd() % 8 == 0) /* the 2^-1022 boundary from either side */
            c.fpr[a] = ldexp(1.0, -1022 - (int)(rnd() % 3)) / c.fpr[k] * (1.0 + (double)((int)(rnd() % 5) - 2) * 0x1p-52);
        uint32_t f = rnd() & ~(0x60000000u | 0xfbu);
        if (rnd() % 16 == 0)
            f |= 1u << (rnd() % 8); /* an enable or RN in one case of 16 */
        if (f & 0x01f80700)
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
        double x = before.fpr[a], y = before.fpr[k], p = expected.fpr[d];
        int low = fabs(x * y) < 0x1p-959 || x * y == 0;
        if (c.jit_exit == X_INTERP) {
            assert(!memcmp(c.fpr, before.fpr, sizeof c.fpr) && c.fpscr == before.fpscr);
            if (low && !(before.fpscr & 0xfb) && fabs(ldexp(x, 256) * ldexp(y, 256)) >= 0x1p-959) {
                fprintf(stderr, "fp-tiny-dmul: left the JIT: a=%a c=%a fpscr %08x\n", x, y, before.fpscr);
                return 1;
            }
            interp++;
            continue;
        }
        if (memcmp(c.fpr, expected.fpr, sizeof c.fpr) || c.fpscr != expected.fpscr) {
            fprintf(stderr, "fp-tiny-dmul MISMATCH n=%u a=%a c=%a fpscr %08x jit %a/%08x interp %a/%08x\n", n, x, y,
                    before.fpscr, c.fpr[d], c.fpscr, p, expected.fpscr);
            return 1;
        }
        jit++;
        denorm += p != 0 && fabs(p) < 0x1p-1022;
        zero += p == 0;
        ux += (expected.fpscr & ~before.fpscr) >> 27 & 1;
    }
    assert(jit > 800000 && denorm > 200000 && zero > 10000 && ux > 1000);
    printf("fp-tiny-dmul: %u in the JIT (%u denormal results, %u zeros, %u with UX new), %u handed to the interpreter, "
           "bit-exact (FPR + FPSCR) vs interpreter PASS\n",
           jit, denorm, zero, ux, interp);
    return 0;
}
