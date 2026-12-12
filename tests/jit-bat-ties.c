/* SPDX-License-Identifier: GPL-2.0-or-later
 * The JIT's ties between SR values and BAT sets (jit.c, bat_tied_ok): what lets a change of BATs keep the code.
 * Host test, no guest code: Mac OS 9's two address spaces alternate without a refusal; the same SR value under other
 * BATs, more BAT sets than the table holds and more SR values than it holds are refused; a forget starts over. */
#include "jit-test.h"

static CPU cpu;
static void space(uint32_t sr0, uint32_t ibat0u, uint32_t ibat1u) {
    for (int n = 0; n < 16; n++)
        cpu.sr[n] = sr0 + (uint32_t)n * 0x100000u;
    memset(&cpu.spr[528], 0, 16 * 4);
    cpu.spr[528] = cpu.spr[536] = ibat0u;
    cpu.spr[530] = cpu.spr[538] = ibat1u;
}
int main(void) {
    for (int i = 0; i < 100000; i++) { /* the task space and the idle task's, as u727's dump shows them */
        space(0x20000000u, 0xffc0007fu, 0x6800001fu);
        if (!bat_tied_ok(&cpu))
            return printf("jit-bat-ties: task space refused at %d\n", i), 1;
        space(0x20000001u, 0, 0);
        if (!bat_tied_ok(&cpu))
            return printf("jit-bat-ties: idle space refused at %d\n", i), 1;
    }
    if (bat_sets != 2 || bat_tied != 32)
        return printf("jit-bat-ties: %u BAT sets, %u ties\n", bat_sets, bat_tied), 1;
    for (uint32_t k = 0; k < 64; k++) { /* XNU's copy windows: a small DBAT moves, by the tlbie list and not by a tie */
        space(0x20000000u, 0xffc0007fu, 0x6800001fu);
        cpu.spr[540] = (0x90000000u + (k << 17)) | 3 << 2 | 2; /* DBAT2: 512 KiB */
        cpu.spr[541] = k << 17 | 2;
        if (!bat_tied_ok(&cpu))
            return printf("jit-bat-ties: a small DBAT window refused at %u\n", k), 1;
    }
    cpu.spr[540] = 0x90000000u | 7 << 2 | 2; /* 1 MiB: a part of the set */
    if (bat_tied_ok(&cpu))
        return printf("jit-bat-ties: a large DBAT under the same SRs accepted\n"), 1;
    space(0x20000000u, 0, 0); /* the task space's SRs without its BATs: its cells and tables would be wrong */
    if (bat_tied_ok(&cpu))
        return printf("jit-bat-ties: an SR value under other BATs accepted\n"), 1;
    cpu.spr[560] = 0x1ffeu; /* a high BAT counts */
    space(0x20000000u, 0xffc0007fu, 0x6800001fu);
    cpu.spr[560] = 0x1ffeu;
    if (bat_tied_ok(&cpu))
        return printf("jit-bat-ties: a changed high BAT accepted\n"), 1;
    bat_forget();
    if (bat_sets || bat_tied || !bat_tied_ok(&cpu) || bat_tied != 16)
        return printf("jit-bat-ties: forget\n"), 1;
    for (uint32_t k = 1; k < BAT_SETS; k++) { /* new SRs with each new BAT set: all fit */
        space(0x30000000u + k, 0x10000003u + (k << 17), 0);
        if (!bat_tied_ok(&cpu))
            return printf("jit-bat-ties: BAT set %u refused\n", k), 1;
    }
    space(0x40000000u, 0x7000001fu, 0);
    if (bat_tied_ok(&cpu))
        return printf("jit-bat-ties: BAT set %d accepted\n", BAT_SETS + 1), 1;
    bat_forget();
    space(0x20000000u, 0, 0);
    for (uint32_t k = 0; k < BAT_TIES / 2 / 16; k++) { /* half the table of SR values */
        for (int n = 0; n < 16; n++)
            cpu.sr[n] = k << 4 | (uint32_t)n;
        if (!bat_tied_ok(&cpu))
            return printf("jit-bat-ties: SR values refused at %u\n", k), 1;
    }
    cpu.sr[0] = 0x00ffffffu;
    if (bat_tied_ok(&cpu))
        return printf("jit-bat-ties: an SR value past the table's half accepted\n"), 1;
    printf("jit-bat-ties: pass\n");
    return 0;
}
