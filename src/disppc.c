/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Ptolemy's PowerPC disassembler: one table of the 32-bit instructions of the G3 and G4 (integer, floating point,
 * system, AltiVec), written from the PowerPC architecture books and the AltiVec programming environments manual.
 *
 * An entry is the instruction's fixed bits, its name and its operands. Every bit that no operand and no name marker
 * accounts for must equal the fixed bits, so reserved fields are checked without a mask per entry, and simplified
 * mnemonics are just earlier entries with more fixed bits (li before addi, blr before bclr).
 *
 * ponytail: no 64-bit instructions (the 970's ld, std, rldicl and the rest read as .long); add their rows when a
 * report has to name G5 code. */
#include "pt_disppc.h"
#include <stdio.h>
#include <string.h>
typedef struct {
    uint32_t value;
    const char *name, *operands;
} PtPpcOp;
/* Operand letters: the field each one prints, and so the bits it accounts for (nd_disppc_bits).
 *   D A B   rD/rS, rA, rB          Z      rA, 0 when the field is 0     m      d(rA)
 *   F f g h frD, frA, frB, frC     V W X Y vD, vA, vB, vC
 *   i u     SIMM, UIMM             S      signed 5 bits at rA           p q r s t  5 bits at rD, rA, rB, MB, ME
 *   c e     crfD, crfS             N      crfD as a number              L      the L bit of a compare
 *   P R     SPR, SR                k K I  CRM, FM, the IMM of mtfsfi    n E    vsldoi's SH, a stream of dst
 *   4 3 2   the element number of vspltb, vsplth, vspltw (its reserved high bits are checked)
 *   j J     the target of b and of bc
 * Name markers: ? "." for Rc, * "o" for OE, ! "." for a vector compare's Rc, & "l" for LK, ^ "a" for AA, and + for the
 * prediction bit of a conditional branch as the G3 and G4 read it (y, the last bit of BO): "+" on a forward branch and
 * on a branch to LR or CTR, "-" on a backward one - the suffix that makes GNU as set the bit. */
static uint32_t nd_disppc_bits(char c) {
    switch (c) {
    case 'D': case 'F': case 'V': case 'p': return 0x03e00000;
    case 'c': case 'N': return 0x03800000;
    case 'L': return 0x00200000;
    case 'E': return 0x00600000;
    case 'A': case 'Z': case 'f': case 'W': case 'q': case 'S': return 0x001f0000;
    case 'e': return 0x001c0000;
    case 'R': case '4': return 0x000f0000;
    case '3': return 0x00070000;
    case '2': return 0x00030000;
    case 'm': return 0x001fffff;
    case 'B': case 'g': case 'X': case 'r': return 0x0000f800;
    case 'h': case 'Y': case 's': return 0x000007c0;
    case 'n': return 0x000003c0;
    case 't': return 0x0000003e;
    case 'i': case 'u': return 0x0000ffff;
    case 'P': return 0x001ff800;
    case 'k': return 0x000ff000;
    case 'K': return 0x01fe0000;
    case 'I': return 0x0000f000;
    case 'j': return 0x03fffffc;
    case 'J': return 0x0000fffc;
    case '?': case '&': return 1;
    case '+': return 0x00200000;
    case '^': return 2;
    case '*': case '!': return 0x400;
    default: return 0;
    }
}
#define OP(op) ((uint32_t)(op) << 26)
#define X(op, xo) (OP(op) | (uint32_t)(xo) << 1)
#define VX(xo) (OP(4) | (xo))
#define BC(bo, bi) (OP(16) | (uint32_t)(bo) << 21 | (uint32_t)(bi) << 16)
#define LR(bo, bi) (X(19, 16) | (uint32_t)(bo) << 21 | (uint32_t)(bi) << 16)
#define CTR(bo, bi) (X(19, 528) | (uint32_t)(bo) << 21 | (uint32_t)(bi) << 16)
static const PtPpcOp nd_disppc_table[] = {
        /* Simplified mnemonics first. */
        {0x60000000, "nop", ""},
        {OP(14), "li", "D,i"},
        {OP(15), "lis", "D,i"},
        {BC(12, 0), "blt&^+", "e,J"}, {BC(12, 1), "bgt&^+", "e,J"}, {BC(12, 2), "beq&^+", "e,J"}, {BC(12, 3), "bso&^+", "e,J"},
        {BC(4, 0), "bge&^+", "e,J"}, {BC(4, 1), "ble&^+", "e,J"}, {BC(4, 2), "bne&^+", "e,J"}, {BC(4, 3), "bns&^+", "e,J"},
        {BC(16, 0), "bdnz&^+", "J"}, {BC(18, 0), "bdz&^+", "J"},
        {LR(20, 0), "blr&", ""},
        {LR(12, 0), "bltlr&+", "e"}, {LR(12, 1), "bgtlr&+", "e"}, {LR(12, 2), "beqlr&+", "e"}, {LR(12, 3), "bsolr&+", "e"},
        {LR(4, 0), "bgelr&+", "e"}, {LR(4, 1), "blelr&+", "e"}, {LR(4, 2), "bnelr&+", "e"}, {LR(4, 3), "bnslr&+", "e"},
        {CTR(20, 0), "bctr&", ""},
        {CTR(12, 0), "bltctr&+", "e"}, {CTR(12, 1), "bgtctr&+", "e"}, {CTR(12, 2), "beqctr&+", "e"}, {CTR(12, 3), "bsoctr&+", "e"},
        {CTR(4, 0), "bgectr&+", "e"}, {CTR(4, 1), "blectr&+", "e"}, {CTR(4, 2), "bnectr&+", "e"}, {CTR(4, 3), "bnsctr&+", "e"},
        {X(31, 339) | 1 << 16, "mfxer", "D"}, {X(31, 339) | 8 << 16, "mflr", "D"}, {X(31, 339) | 9 << 16, "mfctr", "D"},
        {X(31, 467) | 1 << 16, "mtxer", "D"}, {X(31, 467) | 8 << 16, "mtlr", "D"}, {X(31, 467) | 9 << 16, "mtctr", "D"},
        {OP(11), "cmpwi", "c,A,i"}, {OP(10), "cmplwi", "c,A,u"}, {X(31, 0), "cmpw", "c,A,B"}, {X(31, 32), "cmplw", "c,A,B"},
        /* Integer, by primary opcode. */
        {OP(3), "twi", "p,A,i"}, {OP(7), "mulli", "D,A,i"}, {OP(8), "subfic", "D,A,i"},
        {OP(10), "cmpli", "c,L,A,u"}, {OP(11), "cmpi", "c,L,A,i"},
        {OP(12), "addic", "D,A,i"}, {OP(13), "addic.", "D,A,i"}, {OP(14), "addi", "D,A,i"}, {OP(15), "addis", "D,A,i"},
        {OP(16), "bc&^", "p,q,J"}, {0x44000002, "sc", ""}, {OP(18), "b&^", "j"},
        {X(19, 0), "mcrf", "c,e"}, {X(19, 16), "bclr&", "p,q"}, {X(19, 33), "crnor", "p,q,r"}, {X(19, 50), "rfi", ""},
        {X(19, 129), "crandc", "p,q,r"}, {X(19, 150), "isync", ""}, {X(19, 193), "crxor", "p,q,r"},
        {X(19, 225), "crnand", "p,q,r"}, {X(19, 257), "crand", "p,q,r"}, {X(19, 289), "creqv", "p,q,r"},
        {X(19, 417), "crorc", "p,q,r"}, {X(19, 449), "cror", "p,q,r"}, {X(19, 528), "bcctr&", "p,q"},
        {OP(20), "rlwimi?", "A,D,r,s,t"}, {OP(21), "rlwinm?", "A,D,r,s,t"}, {OP(23), "rlwnm?", "A,D,B,s,t"},
        {OP(24), "ori", "A,D,u"}, {OP(25), "oris", "A,D,u"}, {OP(26), "xori", "A,D,u"}, {OP(27), "xoris", "A,D,u"},
        {OP(28), "andi.", "A,D,u"}, {OP(29), "andis.", "A,D,u"},
        {X(31, 0), "cmp", "c,L,A,B"}, {X(31, 4), "tw", "p,A,B"}, {X(31, 8), "subfc*?", "D,A,B"},
        {X(31, 10), "addc*?", "D,A,B"}, {X(31, 11), "mulhwu?", "D,A,B"}, {X(31, 19), "mfcr", "D"},
        {X(31, 20), "lwarx", "D,Z,B"}, {X(31, 23), "lwzx", "D,Z,B"}, {X(31, 24), "slw?", "A,D,B"},
        {X(31, 26), "cntlzw?", "A,D"}, {X(31, 28), "and?", "A,D,B"}, {X(31, 32), "cmpl", "c,L,A,B"},
        {X(31, 40), "subf*?", "D,A,B"}, {X(31, 54), "dcbst", "Z,B"}, {X(31, 55), "lwzux", "D,A,B"},
        {X(31, 60), "andc?", "A,D,B"}, {X(31, 75), "mulhw?", "D,A,B"}, {X(31, 83), "mfmsr", "D"},
        {X(31, 86), "dcbf", "Z,B"}, {X(31, 87), "lbzx", "D,Z,B"}, {X(31, 104), "neg*?", "D,A"},
        {X(31, 119), "lbzux", "D,A,B"}, {X(31, 124), "nor?", "A,D,B"}, {X(31, 136), "subfe*?", "D,A,B"},
        {X(31, 138), "adde*?", "D,A,B"}, {X(31, 144), "mtcrf", "k,D"}, {X(31, 144) | 1 << 20, "mtocrf", "k,D"}, {X(31, 146), "mtmsr", "D"},
        {X(31, 150) | 1, "stwcx.", "D,Z,B"}, {X(31, 151), "stwx", "D,Z,B"}, {X(31, 183), "stwux", "D,A,B"},
        {X(31, 200), "subfze*?", "D,A"}, {X(31, 202), "addze*?", "D,A"}, {X(31, 210), "mtsr", "R,D"},
        {X(31, 215), "stbx", "D,Z,B"}, {X(31, 232), "subfme*?", "D,A"}, {X(31, 234), "addme*?", "D,A"},
        {X(31, 235), "mullw*?", "D,A,B"}, {X(31, 242), "mtsrin", "D,B"}, {X(31, 246), "dcbtst", "Z,B"},
        {X(31, 247), "stbux", "D,A,B"}, {X(31, 266), "add*?", "D,A,B"}, {X(31, 278), "dcbt", "Z,B"},
        {X(31, 279), "lhzx", "D,Z,B"}, {X(31, 284), "eqv?", "A,D,B"}, {X(31, 306), "tlbie", "B"},
        {X(31, 311), "lhzux", "D,A,B"}, {X(31, 316), "xor?", "A,D,B"}, {X(31, 339), "mfspr", "D,P"},
        {X(31, 343), "lhax", "D,Z,B"}, {X(31, 370), "tlbia", ""}, {X(31, 371) | 12 << 16 | 8 << 11, "mftb", "D"}, {X(31, 371) | 13 << 16 | 8 << 11, "mftbu", "D"},
        {X(31, 375), "lhaux", "D,A,B"}, {X(31, 407), "sthx", "D,Z,B"}, {X(31, 412), "orc?", "A,D,B"},
        {X(31, 439), "sthux", "D,A,B"}, {X(31, 444), "or?", "A,D,B"}, {X(31, 459), "divwu*?", "D,A,B"},
        {X(31, 467), "mtspr", "P,D"}, {X(31, 470), "dcbi", "Z,B"}, {X(31, 476), "nand?", "A,D,B"},
        {X(31, 491), "divw*?", "D,A,B"}, {X(31, 512), "mcrxr", "c"}, {X(31, 533), "lswx", "D,Z,B"},
        {X(31, 534), "lwbrx", "D,Z,B"}, {X(31, 535), "lfsx", "F,Z,B"}, {X(31, 536), "srw?", "A,D,B"},
        {X(31, 566), "tlbsync", ""}, {X(31, 567), "lfsux", "F,A,B"}, {X(31, 595), "mfsr", "D,R"},
        {X(31, 597), "lswi", "D,Z,r"}, {X(31, 598), "sync", ""}, {X(31, 599), "lfdx", "F,Z,B"},
        {X(31, 631), "lfdux", "F,A,B"}, {X(31, 659), "mfsrin", "D,B"}, {X(31, 661), "stswx", "D,Z,B"},
        {X(31, 662), "stwbrx", "D,Z,B"}, {X(31, 663), "stfsx", "F,Z,B"}, {X(31, 695), "stfsux", "F,A,B"},
        {X(31, 725), "stswi", "D,Z,r"}, {X(31, 727), "stfdx", "F,Z,B"}, {X(31, 758), "dcba", "Z,B"}, {X(31, 759), "stfdux", "F,A,B"},
        {X(31, 790), "lhbrx", "D,Z,B"}, {X(31, 792), "sraw?", "A,D,B"}, {X(31, 824), "srawi?", "A,D,r"},
        {X(31, 854), "eieio", ""}, {X(31, 918), "sthbrx", "D,Z,B"}, {X(31, 922), "extsh?", "A,D"},
        {X(31, 954), "extsb?", "A,D"}, {X(31, 978), "tlbld", "B"}, {X(31, 982), "icbi", "Z,B"},
        {X(31, 983), "stfiwx", "F,Z,B"}, {X(31, 1010), "tlbli", "B"}, {X(31, 1014), "dcbz", "Z,B"},
        {OP(32), "lwz", "D,m"}, {OP(33), "lwzu", "D,m"}, {OP(34), "lbz", "D,m"}, {OP(35), "lbzu", "D,m"},
        {OP(36), "stw", "D,m"}, {OP(37), "stwu", "D,m"}, {OP(38), "stb", "D,m"}, {OP(39), "stbu", "D,m"},
        {OP(40), "lhz", "D,m"}, {OP(41), "lhzu", "D,m"}, {OP(42), "lha", "D,m"}, {OP(43), "lhau", "D,m"},
        {OP(44), "sth", "D,m"}, {OP(45), "sthu", "D,m"}, {OP(46), "lmw", "D,m"}, {OP(47), "stmw", "D,m"},
        /* Floating point. */
        {OP(48), "lfs", "F,m"}, {OP(49), "lfsu", "F,m"}, {OP(50), "lfd", "F,m"}, {OP(51), "lfdu", "F,m"},
        {OP(52), "stfs", "F,m"}, {OP(53), "stfsu", "F,m"}, {OP(54), "stfd", "F,m"}, {OP(55), "stfdu", "F,m"},
        {X(59, 18), "fdivs?", "F,f,g"}, {X(59, 20), "fsubs?", "F,f,g"}, {X(59, 21), "fadds?", "F,f,g"},
        {X(59, 22), "fsqrts?", "F,g"}, {X(59, 24), "fres?", "F,g"}, {X(59, 25), "fmuls?", "F,f,h"},
        {X(59, 28), "fmsubs?", "F,f,h,g"}, {X(59, 29), "fmadds?", "F,f,h,g"}, {X(59, 30), "fnmsubs?", "F,f,h,g"},
        {X(59, 31), "fnmadds?", "F,f,h,g"},
        {X(63, 0), "fcmpu", "c,f,g"}, {X(63, 12), "frsp?", "F,g"}, {X(63, 14), "fctiw?", "F,g"},
        {X(63, 15), "fctiwz?", "F,g"}, {X(63, 18), "fdiv?", "F,f,g"}, {X(63, 20), "fsub?", "F,f,g"},
        {X(63, 21), "fadd?", "F,f,g"}, {X(63, 22), "fsqrt?", "F,g"}, {X(63, 23), "fsel?", "F,f,h,g"},
        {X(63, 25), "fmul?", "F,f,h"}, {X(63, 26), "frsqrte?", "F,g"}, {X(63, 28), "fmsub?", "F,f,h,g"},
        {X(63, 29), "fmadd?", "F,f,h,g"}, {X(63, 30), "fnmsub?", "F,f,h,g"}, {X(63, 31), "fnmadd?", "F,f,h,g"},
        {X(63, 32), "fcmpo", "c,f,g"}, {X(63, 38), "mtfsb1?", "p"}, {X(63, 40), "fneg?", "F,g"},
        {X(63, 64), "mcrfs", "c,e"}, {X(63, 70), "mtfsb0?", "p"}, {X(63, 72), "fmr?", "F,g"},
        {X(63, 134), "mtfsfi?", "N,I"}, {X(63, 136), "fnabs?", "F,g"}, {X(63, 264), "fabs?", "F,g"},
        {X(63, 583), "mffs?", "F"}, {X(63, 711), "mtfsf?", "K,g"},
        /* AltiVec: memory and streams (primary 31), then primary 4 by the low bits of the extended opcode. */
        {X(31, 6), "lvsl", "V,Z,B"}, {X(31, 38), "lvsr", "V,Z,B"}, {X(31, 7), "lvebx", "V,Z,B"},
        {X(31, 39), "lvehx", "V,Z,B"}, {X(31, 71), "lvewx", "V,Z,B"}, {X(31, 103), "lvx", "V,Z,B"},
        {X(31, 359), "lvxl", "V,Z,B"}, {X(31, 135), "stvebx", "V,Z,B"}, {X(31, 167), "stvehx", "V,Z,B"},
        {X(31, 199), "stvewx", "V,Z,B"}, {X(31, 231), "stvx", "V,Z,B"}, {X(31, 487), "stvxl", "V,Z,B"},
        {X(31, 342), "dst", "Z,B,E"}, {X(31, 342) | 1 << 25, "dstt", "Z,B,E"}, {X(31, 374), "dstst", "Z,B,E"},
        {X(31, 374) | 1 << 25, "dststt", "Z,B,E"}, {X(31, 822), "dss", "E"}, {X(31, 822) | 1 << 25, "dssall", ""},
        {VX(0), "vaddubm", "V,W,X"}, {VX(64), "vadduhm", "V,W,X"}, {VX(128), "vadduwm", "V,W,X"},
        {VX(384), "vaddcuw", "V,W,X"}, {VX(512), "vaddubs", "V,W,X"}, {VX(576), "vadduhs", "V,W,X"},
        {VX(640), "vadduws", "V,W,X"}, {VX(768), "vaddsbs", "V,W,X"}, {VX(832), "vaddshs", "V,W,X"},
        {VX(896), "vaddsws", "V,W,X"}, {VX(1024), "vsububm", "V,W,X"}, {VX(1088), "vsubuhm", "V,W,X"},
        {VX(1152), "vsubuwm", "V,W,X"}, {VX(1408), "vsubcuw", "V,W,X"}, {VX(1536), "vsububs", "V,W,X"},
        {VX(1600), "vsubuhs", "V,W,X"}, {VX(1664), "vsubuws", "V,W,X"}, {VX(1792), "vsubsbs", "V,W,X"},
        {VX(1856), "vsubshs", "V,W,X"}, {VX(1920), "vsubsws", "V,W,X"},
        {VX(2), "vmaxub", "V,W,X"}, {VX(66), "vmaxuh", "V,W,X"}, {VX(130), "vmaxuw", "V,W,X"},
        {VX(258), "vmaxsb", "V,W,X"}, {VX(322), "vmaxsh", "V,W,X"}, {VX(386), "vmaxsw", "V,W,X"},
        {VX(514), "vminub", "V,W,X"}, {VX(578), "vminuh", "V,W,X"}, {VX(642), "vminuw", "V,W,X"},
        {VX(770), "vminsb", "V,W,X"}, {VX(834), "vminsh", "V,W,X"}, {VX(898), "vminsw", "V,W,X"},
        {VX(1026), "vavgub", "V,W,X"}, {VX(1090), "vavguh", "V,W,X"}, {VX(1154), "vavguw", "V,W,X"},
        {VX(1282), "vavgsb", "V,W,X"}, {VX(1346), "vavgsh", "V,W,X"}, {VX(1410), "vavgsw", "V,W,X"},
        {VX(4), "vrlb", "V,W,X"}, {VX(68), "vrlh", "V,W,X"}, {VX(132), "vrlw", "V,W,X"},
        {VX(260), "vslb", "V,W,X"}, {VX(324), "vslh", "V,W,X"}, {VX(388), "vslw", "V,W,X"}, {VX(452), "vsl", "V,W,X"},
        {VX(516), "vsrb", "V,W,X"}, {VX(580), "vsrh", "V,W,X"}, {VX(644), "vsrw", "V,W,X"}, {VX(708), "vsr", "V,W,X"},
        {VX(772), "vsrab", "V,W,X"}, {VX(836), "vsrah", "V,W,X"}, {VX(900), "vsraw", "V,W,X"},
        {VX(1028), "vand", "V,W,X"}, {VX(1092), "vandc", "V,W,X"}, {VX(1156), "vor", "V,W,X"},
        {VX(1220), "vxor", "V,W,X"}, {VX(1284), "vnor", "V,W,X"}, {VX(1540), "mfvscr", "V"}, {VX(1604), "mtvscr", "X"},
        {VX(6), "vcmpequb!", "V,W,X"}, {VX(70), "vcmpequh!", "V,W,X"}, {VX(134), "vcmpequw!", "V,W,X"},
        {VX(198), "vcmpeqfp!", "V,W,X"}, {VX(454), "vcmpgefp!", "V,W,X"}, {VX(518), "vcmpgtub!", "V,W,X"},
        {VX(582), "vcmpgtuh!", "V,W,X"}, {VX(646), "vcmpgtuw!", "V,W,X"}, {VX(710), "vcmpgtfp!", "V,W,X"},
        {VX(774), "vcmpgtsb!", "V,W,X"}, {VX(838), "vcmpgtsh!", "V,W,X"}, {VX(902), "vcmpgtsw!", "V,W,X"},
        {VX(966), "vcmpbfp!", "V,W,X"},
        {VX(8), "vmuloub", "V,W,X"}, {VX(72), "vmulouh", "V,W,X"}, {VX(264), "vmulosb", "V,W,X"},
        {VX(328), "vmulosh", "V,W,X"}, {VX(520), "vmuleub", "V,W,X"}, {VX(584), "vmuleuh", "V,W,X"},
        {VX(776), "vmulesb", "V,W,X"}, {VX(840), "vmulesh", "V,W,X"}, {VX(1544), "vsum4ubs", "V,W,X"},
        {VX(1800), "vsum4sbs", "V,W,X"}, {VX(1608), "vsum4shs", "V,W,X"}, {VX(1672), "vsum2sws", "V,W,X"},
        {VX(1928), "vsumsws", "V,W,X"},
        {VX(10), "vaddfp", "V,W,X"}, {VX(74), "vsubfp", "V,W,X"}, {VX(266), "vrefp", "V,X"},
        {VX(330), "vrsqrtefp", "V,X"}, {VX(394), "vexptefp", "V,X"}, {VX(458), "vlogefp", "V,X"},
        {VX(522), "vrfin", "V,X"}, {VX(586), "vrfiz", "V,X"}, {VX(650), "vrfip", "V,X"}, {VX(714), "vrfim", "V,X"},
        {VX(778), "vcfux", "V,X,q"}, {VX(842), "vcfsx", "V,X,q"}, {VX(906), "vctuxs", "V,X,q"},
        {VX(970), "vctsxs", "V,X,q"}, {VX(1034), "vmaxfp", "V,W,X"}, {VX(1098), "vminfp", "V,W,X"},
        {VX(12), "vmrghb", "V,W,X"}, {VX(76), "vmrghh", "V,W,X"}, {VX(140), "vmrghw", "V,W,X"},
        {VX(268), "vmrglb", "V,W,X"}, {VX(332), "vmrglh", "V,W,X"}, {VX(396), "vmrglw", "V,W,X"},
        {VX(524), "vspltb", "V,X,4"}, {VX(588), "vsplth", "V,X,3"}, {VX(652), "vspltw", "V,X,2"},
        {VX(780), "vspltisb", "V,S"}, {VX(844), "vspltish", "V,S"}, {VX(908), "vspltisw", "V,S"},
        {VX(1036), "vslo", "V,W,X"}, {VX(1100), "vsro", "V,W,X"},
        {VX(14), "vpkuhum", "V,W,X"}, {VX(78), "vpkuwum", "V,W,X"}, {VX(142), "vpkuhus", "V,W,X"},
        {VX(206), "vpkuwus", "V,W,X"}, {VX(270), "vpkshus", "V,W,X"}, {VX(334), "vpkswus", "V,W,X"},
        {VX(398), "vpkshss", "V,W,X"}, {VX(462), "vpkswss", "V,W,X"}, {VX(526), "vupkhsb", "V,X"},
        {VX(590), "vupkhsh", "V,X"}, {VX(654), "vupklsb", "V,X"}, {VX(718), "vupklsh", "V,X"},
        {VX(782), "vpkpx", "V,W,X"}, {VX(846), "vupkhpx", "V,X"}, {VX(974), "vupklpx", "V,X"},
        {VX(32), "vmhaddshs", "V,W,X,Y"}, {VX(33), "vmhraddshs", "V,W,X,Y"}, {VX(34), "vmladduhm", "V,W,X,Y"},
        {VX(36), "vmsumubm", "V,W,X,Y"}, {VX(37), "vmsummbm", "V,W,X,Y"}, {VX(38), "vmsumuhm", "V,W,X,Y"},
        {VX(39), "vmsumuhs", "V,W,X,Y"}, {VX(40), "vmsumshm", "V,W,X,Y"}, {VX(41), "vmsumshs", "V,W,X,Y"},
        {VX(42), "vsel", "V,W,X,Y"}, {VX(43), "vperm", "V,W,X,Y"}, {VX(44), "vsldoi", "V,W,X,n"},
        {VX(46), "vmaddfp", "V,W,Y,X"}, {VX(47), "vnmsubfp", "V,W,Y,X"},
};
int pt_disppc(uint32_t w, uint32_t at, char *text, size_t size) {
    unsigned d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31, c = w >> 6 & 31;
    for (size_t k = 0; k < sizeof nd_disppc_table / sizeof *nd_disppc_table; k++) {
        const PtPpcOp *e = &nd_disppc_table[k];
        const char *name = e->name, *ops = e->operands;
        uint32_t free_bits = 0;
        for (const char *p = name; *p; p++)
            free_bits |= strchr("?&^*!+", *p) ? nd_disppc_bits(*p) : 0;
        for (const char *p = ops; *p; p++)
            free_bits |= nd_disppc_bits(*p);
        if ((w & ~free_bits) != e->value)
            continue;
        if (e->value == X(31, 444) && d == b) /* or rA,rS,rS */
            name = "mr?", ops = "A,D";
        char out[80];
        int n = 0;
        for (const char *p = name; *p; p++) {
            const char *s = *p == '?' ? (w & 1 ? "." : "") : *p == '&' ? (w & 1 ? "l" : "") : *p == '^' ? (w & 2 ? "a" : "") :
                            *p == '*' ? (w & 0x400 ? "o" : "") : *p == '!' ? (w & 0x400 ? "." : "") :
                            *p == '+' ? (!(w & 0x00200000) ? "" : w >> 26 == 16 && w & 0x8000 ? "-" : "+") : NULL;
            n += s ? snprintf(out + n, sizeof out - n, "%s", s) : snprintf(out + n, sizeof out - n, "%c", *p);
        }
        for (const char *p = ops; *p; p++) {
            if (p == ops)
                n += snprintf(out + n, sizeof out - n, " ");
            char *o = out + n;
            size_t m = sizeof out - n;
            int32_t disp;
            switch (*p) {
            case ',': n += snprintf(o, m, ","); continue;
            case 'D': n += snprintf(o, m, "r%u", d); break;
            case 'A': n += snprintf(o, m, "r%u", a); break;
            case 'B': n += snprintf(o, m, "r%u", b); break;
            case 'Z': n += a ? snprintf(o, m, "r%u", a) : snprintf(o, m, "0"); break;
            case 'm': n += snprintf(o, m, a ? "%d(r%u)" : "%d(0)", (int16_t)w, a); break;
            case 'F': n += snprintf(o, m, "f%u", d); break;
            case 'f': n += snprintf(o, m, "f%u", a); break;
            case 'g': n += snprintf(o, m, "f%u", b); break;
            case 'h': n += snprintf(o, m, "f%u", c); break;
            case 'V': n += snprintf(o, m, "v%u", d); break;
            case 'W': n += snprintf(o, m, "v%u", a); break;
            case 'X': n += snprintf(o, m, "v%u", b); break;
            case 'Y': n += snprintf(o, m, "v%u", c); break;
            case 'i': n += snprintf(o, m, "%d", (int16_t)w); break;
            case 'u': n += snprintf(o, m, "0x%x", w & 0xffff); break;
            case 'S': n += snprintf(o, m, "%d", (int)(a ^ 16) - 16); break;
            case 'p': n += snprintf(o, m, "%u", d); break;
            case 'q': case '4': case '3': case '2': n += snprintf(o, m, "%u", a); break;
            case 'r': n += snprintf(o, m, "%u", b); break;
            case 's': n += snprintf(o, m, "%u", c); break;
            case 't': n += snprintf(o, m, "%u", w >> 1 & 31); break;
            case 'c': n += snprintf(o, m, "cr%u", w >> 23 & 7); break;
            case 'N': n += snprintf(o, m, "%u", w >> 23 & 7); break;
            case 'e': n += snprintf(o, m, "cr%u", w >> 18 & 7); break;
            case 'L': n += snprintf(o, m, "%u", w >> 21 & 1); break;
            case 'E': n += snprintf(o, m, "%u", w >> 21 & 3); break;
            case 'P': n += snprintf(o, m, "%u", a | b << 5); break;
            case 'R': n += snprintf(o, m, "%u", w >> 16 & 15); break;
            case 'k': n += snprintf(o, m, "0x%x", w >> 12 & 255); break;
            case 'K': n += snprintf(o, m, "0x%x", w >> 17 & 255); break;
            case 'I': n += snprintf(o, m, "%u", w >> 12 & 15); break;
            case 'n': n += snprintf(o, m, "%u", w >> 6 & 15); break;
            case 'j':
            case 'J':
                disp = *p == 'j' ? (int32_t)((w & 0x03fffffc) ^ 0x02000000) - 0x02000000 : (int16_t)(w & 0xfffc);
                n += snprintf(o, m, "0x%08x", (w & 2 ? 0 : at) + (uint32_t)disp);
                break;
            }
        }
        snprintf(text, size, "%s", out);
        return 1;
    }
    snprintf(text, size, ".long 0x%08x", w);
    return 0;
}
