/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Motorola M68000 Family Programmer's Reference Manual, sections 2, 4 and 6. */
#include "pt_dis68k.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const uint8_t *code;
    size_t avail;
    uint32_t pc;
    unsigned pos, op;
    int short_input, invalid;
} Reader;
typedef struct {
    char s[112];
} Operand;
typedef struct {
    char s[280];
} Line;
static const char *const regs[] = {"d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7",
                                   "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7"};
static const char *const conditions[] = {"t",  "f",  "hi", "ls", "cc", "cs", "ne", "eq",
                                         "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"};
static const char sizes[] = "bwl";

/* snprintf into out, as much as fits. */
static void format(char *out, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out, cap, fmt, ap);
    va_end(ap);
}
#define SET(x, ...) format((x).s, sizeof((x).s), __VA_ARGS__)
/* The next 16-bit word of the instruction (big-endian); with too few bytes, 0 and short_input set. */
static unsigned word(Reader *r) {
    if (r->avail - r->pos < 2) {
        r->short_input = 1;
        return 0;
    }
    unsigned v = (unsigned)r->code[r->pos] << 8 | r->code[r->pos + 1];
    r->pos += 2;
    return v;
}
static uint32_t longword(Reader *r) {
    uint32_t hi = word(r);
    return hi << 16 | word(r);
}
static int32_t sx(unsigned v, unsigned bits) {
    unsigned sign = 1u << (bits - 1);
    return (int32_t)(v & (sign - 1)) - (int32_t)(v & sign);
}
static Operand literal(const char *s) {
    Operand a;
    SET(a, "%s", s);
    return a;
}
/* An immediate operand of size sz (0 byte, 1 word, 2 long), as #$value. */
static Operand immediate(Reader *r, unsigned sz) {
    uint32_t v = sz == 2 ? longword(r) : word(r);
    Operand a;
    SET(a, "#$%x", sz == 0 ? v & 255 : v);
    return a;
}
/* Appends ", item" (or item alone) to an operand list. */
static void join(char *buf, size_t cap, const char *item) {
    if (!*item)
        return;
    size_t used = strlen(buf);
    format(buf + used, cap - used, "%s%s", used ? ", " : "", item);
}
/* A signed displacement as text. */
static Operand disp(int32_t v) {
    Operand o;
    if (v < 0)
        SET(o, "-$%x", 0u - (uint32_t)v);
    else
        SET(o, "$%x", (uint32_t)v);
    return o;
}
/* The brief or full extension word of (d8,An,Xn) and the 68020 memory-indirect forms, on base An or the PC. */
static Operand indexed(Reader *r, const char *base, int pc) {
    uint32_t here = r->pc + r->pos;
    unsigned e = word(r), scale = 1u << ((e >> 9) & 3);
    Operand ix, pre = {{0}}, post = {{0}}, out;
    SET(ix, "%s.%c", regs[e >> 12], (e & 0x800) ? 'l' : 'w');
    if (scale != 1)
        format(ix.s + 4, sizeof(ix.s) - 4, " * %u", scale);
    if (!(e & 0x100)) {
        int32_t d = sx(e, 8);
        Operand displacement = disp(d);
        if (pc)
            SET(displacement, "$%x", here + (uint32_t)d);
        SET(out, "%s(%s, %s)", (pc || d) ? displacement.s : "", base, ix.s);
        return out;
    }
    unsigned bd = (e >> 4) & 3, indirect = e & 7;
    if (!bd || (e & 8) || indirect == 4 || ((e & 0x40) && indirect >= 4) || (e & 0xf0) == 0xd0) {
        r->invalid = 1;
        return literal("");
    }
    int32_t b = 0, outer = 0;
    if (bd == 2)
        b = sx(word(r), 16);
    if (bd == 3)
        b = (int32_t)longword(r);
    if ((indirect & 3) == 2)
        outer = sx(word(r), 16);
    if ((indirect & 3) == 3)
        outer = (int32_t)longword(r);
    if (bd >= 2) {
        Operand d = disp(b);
        if (pc && !(e & 0x80))
            SET(d, "$%x", here + (uint32_t)b);
        join(pre.s, sizeof(pre.s), d.s);
    }
    if (!(e & 0x80))
        join(pre.s, sizeof(pre.s), base);
    if (!(e & 0x40)) {
        if (indirect < 4)
            join(pre.s, sizeof(pre.s), ix.s);
        else
            join(post.s, sizeof(post.s), ix.s);
    }
    if ((indirect & 3) >= 2) {
        Operand d = disp(outer);
        join(post.s, sizeof(post.s), d.s);
    }
    if (indirect)
        SET(out, "([%s]%s%s)", pre.s, *post.s ? ", " : "", post.s);
    else
        SET(out, "(%s)", *pre.s ? pre.s : "$0");
    return out;
}

enum {
    DN = 1,
    AN = 2,
    AI = 4,
    POST = 8,
    PRE = 16,
    AD = 32,
    AX = 64,
    AW = 128,
    AL = 256,
    PD = 512,
    PX = 1024,
    IMM = 2048,
    MEMALT = AI | POST | PRE | AD | AX | AW | AL,
    ALTER = DN | MEMALT,
    CONTROL = AI | AD | AX | AW | AL | PD | PX,
    DATA = ALTER | PD | PX | IMM,
    ALL = DATA | AN
};
/* The effective address of a 6-bit mode/register field, for an operand of size sz; marked illegal when its mode is not
 * in `legal`. */
static Operand ea(Reader *r, unsigned field, unsigned sz, unsigned legal) {
    unsigned m = field >> 3, n = field & 7, k = m < 7 ? m : 7 + n;
    Operand o;
    if (!(legal & (1u << k))) {
        r->invalid = 1;
        return literal("");
    }
    const char *a = regs[n + 8];
    switch (k) {
    case 0:
    case 1:
        return literal(regs[m * 8 + n]);
    case 2:
        SET(o, "(%s)", a);
        break;
    case 3:
        SET(o, "(%s)+", a);
        break;
    case 4:
        SET(o, "-(%s)", a);
        break;
    case 5: {
        Operand d = disp(sx(word(r), 16));
        SET(o, "%s(%s)", d.s, a);
        break;
    }
    case 6:
        return indexed(r, a, 0);
    case 7:
        SET(o, "$%x.w", word(r));
        break;
    case 8:
        SET(o, "$%x.l", longword(r));
        break;
    case 9: {
        uint32_t pc = r->pc + r->pos;
        SET(o, "$%x(pc)", pc + (uint32_t)sx(word(r), 16));
        break;
    }
    case 10:
        return indexed(r, "pc", 1);
    default:
        return immediate(r, sz);
    }
    return o;
}
static void binary(Line *l, const char *name, unsigned sz, Operand src, Operand dst) {
    SET(*l, "%s.%c %s, %s", name, sizes[sz], src.s, dst.s);
}
static void unary(Line *l, const char *name, unsigned sz, Operand arg) {
    SET(*l, "%s.%c %s", name, sizes[sz], arg.s);
}
/* A MOVEM register mask as a list with ranges (d0-d3/a0); `reverse` for the predecrement order. */
static Operand reglist(unsigned mask, int reverse) {
    unsigned ordered = 0;
    for (unsigned i = 0; i < 16; i++)
        if (mask & (1u << i))
            ordered |= 1u << (reverse ? 15 - i : i);
    Operand o = {{0}};
    for (unsigned i = 0; i < 16;) {
        if (!(ordered & (1u << i))) {
            i++;
            continue;
        }
        unsigned first = i;
        while ((i & 7) != 7 && (ordered & (2u << i)))
            i++;
        size_t used = strlen(o.s);
        format(o.s + used, sizeof(o.s) - used, "%s%s%s%s", used ? "/" : "", regs[first], i != first ? "-" : "",
               i != first ? regs[i] : "");
        i++;
    }
    return mask ? o : literal("#$0");
}
/* The operand form of ABCD, SBCD, ADDX and SUBX: Dn, or -(An) (`mem`), or (An)+ (`post`). */
static Operand pairreg(unsigned reg, int mem, int post) {
    Operand a;
    if (!mem)
        return literal(regs[reg]);
    SET(a, post ? "(a%u)+" : "-(a%u)", reg);
    return a;
}
/* Line 0: bit operations, MOVEP, immediate arithmetic and logic (to CCR and SR too), CMP2/CHK2, MOVES. */
static void group0(Reader *r, Line *l) {
    unsigned op = r->op, f = op & 63, hi = op >> 8, sz = (op >> 6) & 3, dn = (op >> 9) & 7;
    if ((op & 0xf138) == 0x0108) {
        Operand a = ea(r, 40 + (op & 7), 1, AD), d = literal(regs[dn]);
        binary(l, "movep", 1 + ((op >> 6) & 1), op & 128 ? d : a, op & 128 ? a : d);
    } else if ((op & 0x100) || hi == 8) {
        static const char *const names[] = {"btst", "bchg", "bclr", "bset"};
        unsigned mask = sz ? ALTER : DATA;
        if (!(op & 0x100))
            mask &= ~IMM;
        Operand s;
        if (op & 0x100)
            s = literal(regs[dn]);
        else {
            /* M68000PRM p. 4-58 gives static BSET a nine-bit field. */
            unsigned ext = word(r);
            if (ext > (sz == 3 ? 511u : 255u))
                r->invalid = 1;
            SET(s, "#$%x", ext);
        }
        Operand a = ea(r, f, 0, mask);
        binary(l, names[sz], f < 8 ? 2 : 0, s, a);
    } else if (op == 0x0cfc || op == 0x0efc) {
        unsigned a = word(r), b = word(r);
        if ((a | b) & 0x0e38)
            r->invalid = 1;
        SET(*l, "cas2.%c d%u:d%u,d%u:d%u,(%s):(%s)", sizes[(op >> 9 & 1) + 1], a & 7, b & 7, a >> 6 & 7, b >> 6 & 7,
            regs[a >> 12], regs[b >> 12]);
    } else if (sz == 3 && hi >= 10) {
        unsigned ext = word(r);
        if (ext & 0xfe38)
            r->invalid = 1;
        Operand a = ea(r, f, 0, MEMALT);
        SET(*l, "cas.%c d%u, d%u, %s", sizes[(hi - 10) / 2], ext & 7, ext >> 6 & 7, a.s);
    } else if (sz == 3 && hi == 6) {
        if (f < 16) {
            SET(*l, "rtm %s", regs[f]);
            return;
        }
        unsigned ext = word(r);
        if (ext > 255)
            r->invalid = 1;
        Operand a = ea(r, f, 0, CONTROL);
        SET(*l, "callm #$%x, %s", ext & 255, a.s);
    } else if (sz == 3 && hi <= 4) {
        unsigned ext = word(r);
        if (ext & 0x7ff)
            r->invalid = 1;
        Operand a = ea(r, f, hi / 2, CONTROL);
        binary(l, ext & 0x800 ? "chk2" : "cmp2", hi / 2, a, literal(regs[ext >> 12]));
    } else if (hi == 14 && sz != 3) {
        unsigned ext = word(r);
        if (ext & 0x7ff)
            r->invalid = 1;
        Operand a = ea(r, f, sz, MEMALT), d = literal(regs[ext >> 12]);
        binary(l, "moves", sz, ext & 0x800 ? d : a, ext & 0x800 ? a : d);
    } else if (sz < 3 && hi <= 12 && hi != 8) {
        static const char *const names[] = {"ori", "andi", "subi", "addi", "", "eori", "cmpi"};
        Operand src, dst;
        if (f == 60 && sz == 0 && (hi == 0 || hi == 2 || hi == 10)) {
            unsigned ext = word(r);
            if (ext > 255)
                r->invalid = 1;
            SET(src, "#$%x", ext & 255);
        } else
            src = immediate(r, sz);
        if (f == 60 && (hi == 0 || hi == 2 || hi == 10) && sz < 2)
            dst = literal(sz ? "sr" : "ccr");
        else
            dst = ea(r, f, sz, ALTER | (hi == 12 ? (PD | PX) : 0));
        binary(l, names[hi / 2], sz, src, dst);
    } else
        r->invalid = 1;
}
/* The name of a MOVEC control register (SFC, DFC, CACR, USP, VBR, CAAR, MSP, ISP, ...). */
static const char *controlreg(unsigned id) {
    switch (id) {
    case 0:
        return "sfc";
    case 1:
        return "dfc";
    case 2:
        return "cacr";
    case 0x800:
        return "usp";
    case 0x801:
        return "vbr";
    case 0x802:
        return "caar";
    case 0x803:
        return "msp";
    case 0x804:
        return "isp";
    default:
        return NULL;
    }
}
/* Line 4: the miscellaneous instructions (LEA, PEA, CLR, NEG, NOT, TST, MOVEM, MOVEC, TRAP, LINK, RTS, JSR, ...). */
static void group4(Reader *r, Line *l) {
    unsigned op = r->op, f = op & 63, sz = (op >> 6) & 3, n = op & 7, d = (op >> 9) & 7;
    Operand a;
    if ((op & 0xfff8) == 0x49c0)
        unary(l, "extb", 2, literal(regs[n]));
    else if ((op & 0xf1c0) == 0x41c0) {
        a = ea(r, f, 2, CONTROL);
        binary(l, "lea", 2, a, literal(regs[8 + d]));
    } else if ((op & 0xf1c0) == 0x4180 || (op & 0xf1c0) == 0x4100) {
        sz = (op & 128) ? 1 : 2;
        a = ea(r, f, sz, DATA);
        binary(l, "chk", sz, a, literal(regs[d]));
    } else if ((op & 0xfff8) == 0x4808 || (op & 0xfff8) == 0x4e50) {
        sz = (op & 0x200) ? 1 : 2;
        binary(l, "link", sz, literal(regs[8 + n]), immediate(r, sz));
    } else if ((op & 0xfff8) == 0x4848)
        SET(*l, "bkpt #$%x", n);
    else if ((op & 0xfff8) == 0x4840)
        SET(*l, "swap d%u", n);
    else if ((op & 0xffc0) == 0x4840) {
        a = ea(r, f, 2, CONTROL);
        unary(l, "pea", 2, a);
    } else if ((op & 0xffb8) == 0x4880)
        unary(l, "ext", (op & 64) ? 2 : 1, literal(regs[n]));
    else if ((op & 0xfb80) == 0x4880) {
        unsigned mask = word(r);
        int load = !!(op & 0x400);
        Operand list = reglist(mask, (f >> 3) == 4);
        sz = (op & 64) ? 2 : 1;
        a = ea(r, f, sz, load ? (CONTROL | POST) : ((CONTROL & ~(PD | PX)) | PRE));
        binary(l, "movem", sz, load ? a : list, load ? list : a);
    } else if ((op & 0xff80) == 0x4c00) {
        unsigned e = word(r), hi = e & 7, lo = e >> 12 & 7;
        int div = !!(op & 64);
        if (e & 0x83f8)
            r->invalid = 1;
        a = ea(r, f, 2, DATA);
        const char *name = div ? (e & 0x800 ? "divs" : "divu") : (e & 0x800 ? "muls" : "mulu");
        if ((e & 0x400) || (div && hi != lo))
            SET(*l, "%s%s.l %s, d%u:d%u", name, (div && !(e & 0x400)) ? "l" : "", a.s, hi, lo);
        else
            SET(*l, "%s.l %s, d%u", name, a.s, lo);
    } else if (op == 0x4afc)
        SET(*l, "illegal #$4afc");
    else if ((op & 0xffc0) == 0x4ac0)
        unary(l, "tas", 0, ea(r, f, 0, ALTER));
    else if ((op & 0xffc0) == 0x4800)
        unary(l, "nbcd", 0, ea(r, f, 0, ALTER));
    else if ((op & 0xffc0) == 0x40c0 || (op & 0xffc0) == 0x42c0 || (op & 0xffc0) == 0x44c0 || (op & 0xffc0) == 0x46c0) {
        int to = !!(op & 0x400);
        Operand special = literal(((op & 0x600) == 0x200 || (op & 0x600) == 0x400) ? "ccr" : "sr");
        a = ea(r, f, 1, to ? DATA : ALTER);
        binary(l, "move", 1, to ? a : special, to ? special : a);
    } else if (op < 0x4c00 && sz != 3 && !((op >> 8) & 1) && (op >> 8) != 0x48) {
        static const char *const names[] = {"negx", "clr", "neg", "not", "", "tst"};
        a = ea(r, f, sz, (op >> 8) == 0x4a ? (DATA | (sz ? AN : 0)) : ALTER);
        unary(l, names[(op >> 9) & 7], sz, a);
    } else if ((op & 0xfff0) == 0x4e40)
        SET(*l, "trap #$%x", op & 15);
    else if ((op & 0xfff8) == 0x4e58)
        SET(*l, "unlk a%u", n);
    else if ((op & 0xfff0) == 0x4e60)
        SET(*l, op & 8 ? "move usp, a%u" : "move a%u, usp", n);
    else if (op >= 0x4e70 && op <= 0x4e77) {
        static const char *const system[] = {"reset", "nop", "stop", "rte", "rtd", "rts", "trapv", "rtr"};
        if (op == 0x4e72 || op == 0x4e74)
            SET(*l, "%s #$%x", system[n], word(r));
        else
            SET(*l, "%s", system[n]);
    } else if (op == 0x4e7a || op == 0x4e7b) {
        unsigned e = word(r);
        const char *c = controlreg(e & 0xfff);
        if (!c) {
            r->invalid = 1;
            return;
        }
        SET(*l, "movec %s, %s", op & 1 ? regs[e >> 12] : c, op & 1 ? c : regs[e >> 12]);
    } else if ((op & 0xff80) == 0x4e80) {
        a = ea(r, f, 2, CONTROL);
        SET(*l, "%s %s", op & 64 ? "jmp" : "jsr", a.s);
    } else
        r->invalid = 1;
}

/* Lines 8, 9, B, C and D: OR, SUB, CMP, EOR, AND, ADD and their address and extended forms, SBCD/ABCD, PACK/UNPK, EXG,
 * the word MUL and DIV. */
static void arithmetic(Reader *r, Line *l, unsigned top) {
    unsigned op = r->op, f = op & 63, d = op >> 9 & 7, n = op & 7, mode = op >> 6 & 7, sz = mode & 3;
    Operand dn = literal(regs[d]), a;
    static const char *const names[] = {"or", "sub", "", "cmp", "and", "add"};
    if ((top == 8 || top == 12) && (op & 0x1f0) == 0x100) {
        binary(l, top == 8 ? "sbcd" : "abcd", 0, pairreg(n, op & 8, 0), pairreg(d, op & 8, 0));
    } else if (top == 8 && ((op & 0x1f0) == 0x140 || (op & 0x1f0) == 0x180)) {
        Operand s = pairreg(n, op & 8, 0), t = pairreg(d, op & 8, 0);
        SET(*l, "%s %s, %s, #$%x", op & 128 ? "unpk" : "pack", s.s, t.s, word(r));
    } else if (top == 12 && ((op & 0x1f8) == 0x140 || (op & 0x1f8) == 0x148 || (op & 0x1f8) == 0x188)) {
        binary(l, "exg", 2, literal(regs[d + ((op & 0xf8) == 0x48 ? 8 : 0)]), literal(regs[n + ((op & 8) ? 8 : 0)]));
    } else if ((top == 9 || top == 13) && (op & 0x130) == 0x100 && sz != 3) {
        binary(l, top == 9 ? "subx" : "addx", sz, pairreg(n, op & 8, 0), pairreg(d, op & 8, 0));
    } else if (top == 11 && (op & 0x138) == 0x108 && sz != 3) {
        binary(l, "cmpm", sz, pairreg(n, 1, 1), pairreg(d, 1, 1));
    } else if (sz == 3) {
        if (top == 8 || top == 12) {
            const char *name = top == 8 ? (mode == 7 ? "divs" : "divu") : (mode == 7 ? "muls" : "mulu");
            binary(l, name, 1, ea(r, f, 1, DATA), dn);
        } else {
            sz = mode == 7 ? 2 : 1;
            binary(l, top == 11 ? "cmpa" : top == 13 ? "adda" : "suba", sz, ea(r, f, sz, ALL), literal(regs[8 + d]));
        }
    } else if (mode < 4) {
        unsigned mask = DATA | ((top == 9 || top == 11 || top == 13) && sz ? AN : 0);
        binary(l, names[top - 8], sz, ea(r, f, sz, mask), dn);
    } else {
        a = ea(r, f, sz, top == 11 ? ALTER : MEMALT);
        binary(l, top == 11 ? "eor" : names[top - 8], sz, dn, a);
    }
}
/* Line E: shifts and rotates of registers and memory, and the 68020 bit-field instructions. */
static void shifts(Reader *r, Line *l) {
    unsigned op = r->op, f = op & 63, d = op >> 9 & 7, sz = op >> 6 & 3;
    static const char *const names[] = {"asr", "asl", "lsr", "lsl", "roxr", "roxl", "ror", "rol"};
    if (sz < 3) {
        unsigned kind = (op >> 3 & 3) * 2 + (op >> 8 & 1);
        Operand s;
        if (op & 32)
            s = literal(regs[d]);
        else
            SET(s, "#$%x", d ? d : 8);
        binary(l, names[kind], sz, s, literal(regs[op & 7]));
    } else if (!(op & 0x800))
        unary(l, names[op >> 8 & 7], 1, ea(r, f, 1, MEMALT));
    else {
        static const char *const bf[] = {"bftst", "bfextu", "bfchg", "bfexts", "bfclr", "bfffo", "bfset", "bfins"};
        unsigned kind = op >> 8 & 7, e = word(r), offset = e >> 6 & 31, width = e & 31;
        int dest = (kind & 1) != 0, modifies = kind == 2 || kind == 4 || kind >= 6;
        if ((e & 0x8000) || (!dest && (e & 0x7000)) || ((e & 0x800) && offset >= 8) || ((e & 32) && width >= 8))
            r->invalid = 1;
        Operand a = ea(r, f, 1, DN | (modifies ? (CONTROL & ~(PD | PX)) : CONTROL)), o, w;
        if (e & 0x800)
            o = literal(regs[offset & 7]);
        else
            SET(o, "%u", offset);
        if (e & 32)
            w = literal(regs[width & 7]);
        else
            SET(w, "%u", width ? width : 32);
        unsigned reg = e >> 12 & 7;
        if (kind == 7)
            SET(*l, "%s d%u, %s{%s:%s}", bf[kind], reg, a.s, o.s, w.s);
        else if (dest)
            SET(*l, "%s %s{%s:%s}, d%u", bf[kind], a.s, o.s, w.s, reg);
        else
            SET(*l, "%s %s{%s:%s}", bf[kind], a.s, o.s, w.s);
    }
}
/* One instruction by its top four bits (the line). */
static void decode(Reader *r, Line *l) {
    unsigned op = r->op, top = op >> 12, f = op & 63, sz = op >> 6 & 3, d = op >> 9 & 7, c = op >> 8 & 15;
    if (top == 0)
        group0(r, l);
    else if (top <= 3) {
        sz = top == 1 ? 0 : top == 2 ? 2 : 1;
        unsigned df = (op >> 3 & 0x38) | d;
        Operand s = ea(r, f, sz, sz ? ALL : DATA);
        Operand t = ea(r, df, sz, ALTER | (sz ? AN : 0));
        binary(l, df / 8 == 1 ? "movea" : "move", sz, s, t);
    } else if (top == 4)
        group4(r, l);
    else if (top == 5) {
        if (sz != 3) {
            Operand q;
            SET(q, "#$%x", d ? d : 8);
            binary(l, (op & 0x100) ? "subq" : "addq", sz, q, ea(r, f, sz, ALTER | (sz ? AN : 0)));
        } else if ((f >> 3) == 1) {
            uint32_t target = r->pc + 2 + (uint32_t)sx(word(r), 16);
            SET(*l, "db%s d%u, $%x", c == 1 ? "ra" : conditions[c], f & 7, target);
        } else if (f >= 58 && f <= 60) {
            if (f == 60)
                SET(*l, "trap%s", conditions[c]);
            else {
                sz = f == 58 ? 1 : 2;
                Operand a = immediate(r, sz);
                SET(*l, "trap%s.%c %s", conditions[c], sizes[sz], a.s);
            }
        } else {
            Operand a = ea(r, f, 0, ALTER);
            SET(*l, "s%s.b %s", conditions[c], a.s);
        }
    } else if (top == 6) {
        int32_t off = sx(op, 8);
        sz = 0;
        if (!off) {
            sz = 1;
            off = sx(word(r), 16);
        } else if (off == -1) {
            sz = 2;
            off = (int32_t)longword(r);
        }
        SET(*l, "b%s.%c $%x", c == 0 ? "ra" : c == 1 ? "sr" : conditions[c], sizes[sz], r->pc + 2 + (uint32_t)off);
    } else if (top == 7 && !(op & 0x100))
        SET(*l, "moveq #$%x, d%u", op & 255, d);
    else if ((top >= 8 && top <= 13) && top != 10)
        arithmetic(r, l, top);
    else if (top == 14)
        shifts(r, l);
    else
        r->invalid = 1;
}
unsigned pt_dis68k(const uint8_t *code, size_t avail, uint32_t address, char *text, size_t size) {
    if (size)
        text[0] = 0;
    if (avail < 2)
        return 0;
    Reader r = {.code = code, .avail = avail, .pc = address};
    r.op = word(&r);
    Line l = {{0}};
    decode(&r, &l);
    if (r.invalid) {
        if (size)
            format(text, size, "dc.w $%04x", r.op);
        return 2;
    }
    if (r.short_input)
        return 0;
    if (size)
        format(text, size, "%s", l.s);
    return r.pos;
}
