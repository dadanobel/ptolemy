/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Operand fields and lengths from Motorola M68000PRM, sections 2, 4 and 6. */
#include "pt_dis68k.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
static void check(const uint8_t *data, unsigned length, const char *expected) {
    char text[256], small[9];
    unsigned used = pt_dis68k(data, length, 0x1000, text, sizeof(text));
    if (used != length || strcmp(text, expected)) {
        fprintf(stderr, "%02x%02x: got %u [%s], expected %u [%s]\n", data[0], data[1], used, text, length, expected);
        abort();
    }
    for (unsigned i = 0; i < length; i++) {
        uint8_t *edge = i ? malloc(i) : NULL;
        if (i) {
            assert(edge);
            memcpy(edge, data, i);
        }
        assert(pt_dis68k(edge, i, 0x1000, text, sizeof(text)) == 0 && text[0] == 0);
        free(edge);
    }
    for (size_t size = 0; size < sizeof(small) - 1; size++) {
        memset(small, '!', sizeof(small));
        assert(pt_dis68k(data, length, 0x1000, size ? small + 1 : NULL, size) == length);
        assert(small[0] == '!' && small[size + 1] == '!');
        if (size) {
            size_t count = strlen(expected);
            if (count >= size)
                count = size - 1;
            assert(small[count + 1] == 0 && !memcmp(small + 1, expected, count));
        }
    }
    checks++;
}
static const struct {
    const char *hex, *text;
} fixtures[] = {{"4eb001e216170004", "jsr ([$1617], $4)"},
                {"4eb011230002fffc0000", "jsr ([$2, a0, d1.w], -$40000)"},
                {"4eb013260002fffe", "jsr ([$2, a0], d1.w * 2, -$2)"},
                {"4eb00150", "jsr (a0)"},
                {"4ebbaafe", "jsr $1000(pc, a2.l * 2)"},
                {"4eba8000", "jsr $ffff9002(pc)"},
                {"4ef8ff20", "jmp $ff20.w"},
                {"227cff801234", "movea.l #$ff801234, a1"},
                {"3078ff80", "movea.w $ff80.w, a0"},
                {"20fc12345678", "move.l #$12345678, (a0)+"},
                {"1120", "move.b -(a0), -(a0)"},
                {"08c501af", "bset.l #$1af, d5"},
                {"4c546c06", "divs.l (a4), d6:d6"},
                {"4e70", "reset"},
                {"4e71", "nop"},
                {"4e72a000", "stop #$a000"},
                {"4e73", "rte"},
                {"4e74fffc", "rtd #$fffc"},
                {"4e75", "rts"},
                {"4e76", "trapv"},
                {"4e77", "rtr"},
                {"4afc", "illegal #$4afc"},
                {"48e7c0c0", "movem.l d0-d1/a0-a1, -(a7)"},
                {"4c981103", "movem.w (a0)+, d0-d1/a0/a4"},
                {"48d00000", "movem.l #$0, (a0)"},
                {"4cba00000030", "movem.w $1034(pc), #$0"},
                {"4ef912345678", "jmp $12345678.l"},
                {"41f80020", "lea.l $20.w, a0"},
                {"48700004", "pea.l $4(a0, d0.w)"},
                {"4e7b0801", "movec d0, vbr"},
                {"4e7a3802", "movec caar, d3"},
                {"4e7b9002", "movec a1, cacr"},
                {"4808fffffff0", "link.l a0, #$fffffff0"},
                {"4e50fff0", "link.w a0, #$fff0"},
                {"4e5b", "unlk a3"},
                {"4e65", "move a5, usp"},
                {"4e6d", "move usp, a5"},
                {"4e4f", "trap #$f"},
                {"484f", "bkpt #$7"},
                {"4650", "not.w (a0)"},
                {"4001", "negx.b d1"},
                {"4480", "neg.l d0"},
                {"4210", "clr.b (a0)"},
                {"40c1", "move.w sr, d1"},
                {"42c1", "move.w ccr, d1"},
                {"44c1", "move.w d1, ccr"},
                {"46c1", "move.w d1, sr"},
                {"4ad2", "tas.b (a2)"},
                {"4812", "nbcd.b (a2)"},
                {"4a7c0001", "tst.w #$1"},
                {"49c1", "extb.l d1"},
                {"4881", "ext.w d1"},
                {"48c1", "ext.l d1"},
                {"4841", "swap d1"},
                {"4182", "chk.w d2, d0"},
                {"4102", "chk.l d2, d0"},
                {"0188fffc", "movep.w d0, -$4(a0)"},
                {"01080000", "movep.w $0(a0), d0"},
                {"0160", "bchg.b d0, -(a0)"},
                {"0800001f", "btst.l #$1f, d0"},
                {"00100080", "ori.b #$80, (a0)"},
                {"00502000", "ori.w #$2000, (a0)"},
                {"003c0004", "ori.b #$4, ccr"},
                {"027cefff", "andi.w #$efff, sr"},
                {"0a3c0001", "eori.b #$1, ccr"},
                {"048100000007", "subi.l #$7, d1"},
                {"06020080", "addi.b #$80, d2"},
                {"0c7a00300004", "cmpi.w #$30, $1008(pc)"},
                {"02d01800", "chk2.w (a0), d1"},
                {"00d08000", "cmp2.b (a0), a0"},
                {"04d02000", "cmp2.l (a0), d2"},
                {"0cfc80419082", "cas2.w d1:d2,d1:d2,(a0):(a1)"},
                {"0efc00410082", "cas2.l d1:d2,d1:d2,(d0):(d0)"},
                {"0ad00041", "cas.b d1, d1, (a0)"},
                {"0cd00081", "cas.w d1, d2, (a0)"},
                {"0ed00102", "cas.l d2, d4, (a0)"},
                {"0e101800", "moves.b d1, (a0)"},
                {"0e509000", "moves.w (a0), a1"},
                {"0e90f800", "moves.l a7, (a0)"},
                {"06d00005", "callm #$5, (a0)"},
                {"06cd", "rtm a5"},
                {"4c010401", "mulu.l d1, d1:d0"},
                {"4c010800", "muls.l d1, d0"},
                {"4c410401", "divu.l d1, d1:d0"},
                {"4c410801", "divsl.l d1, d1:d0"},
                {"4c410001", "divul.l d1, d1:d0"},
                {"4c410800", "divs.l d1, d0"},
                {"80c1", "divu.w d1, d0"},
                {"c1c2", "muls.w d2, d0"},
                {"50faabcd", "trapt.w #$abcd"},
                {"51fb12345678", "trapf.l #$12345678"},
                {"5ffc", "traple"},
                {"5ec8fffc", "dbgt d0, $ffe"},
                {"51c80002", "dbra d0, $1004"},
                {"6600fffe", "bne.w $1000"},
                {"61ffffffeffc", "bsr.l $fffffffe"},
                {"50a80010", "addq.l #$8, $10(a0)"},
                {"514f", "subq.w #$8, a7"},
                {"81400000", "pack d0, d0, #$0"},
                {"8189fff0", "unpk -(a1), -(a0), #$fff0"},
                {"8108", "sbcd.b -(a0), -(a0)"},
                {"c108", "abcd.b -(a0), -(a0)"},
                {"d108", "addx.b -(a0), -(a0)"},
                {"9140", "subx.w d0, d0"},
                {"b188", "cmpm.l (a0)+, (a0)+"},
                {"c189", "exg.l d0, a1"},
                {"83d0", "divs.w (a0), d1"},
                {"b3ca", "cmpa.l a2, a1"},
                {"90c9", "suba.w a1, a0"},
                {"d3ca", "adda.l a2, a1"},
                {"b181", "eor.l d0, d1"},
                {"d310", "add.b d1, (a0)"},
                {"e030", "roxr.b d0, d0"},
                {"e2d1", "lsr.w (a1)"},
                {"e7d4", "rol.w (a4)"},
                {"e8d00820", "bftst (a0){d0:d0}"},
                {"e9c02844", "bfextu d0{d1:4}, d2"},
                {"eac00000", "bfchg d0{0:32}"},
                {"ebc01000", "bfexts d0{0:32}, d1"},
                {"ecc00000", "bfclr d0{0:32}"},
                {"edd001c0", "bfffo (a0){7:32}, d0"},
                {"eed00008", "bfset (a0){0:8}"},
                {"efc011c0", "bfins d1, d0{7:32}"},
                {"a9f4", "dc.w $a9f4"},
                {"f200", "dc.w $f200"},
                {"ffff", "dc.w $ffff"},
                {"7100", "dc.w $7100"},
                {"4e78", "dc.w $4e78"},
                {"1e48", "dc.w $1e48"}};
static void field_tests(void) {
    char text[100];
    for (unsigned d = 0; d < 8; d++)
        for (unsigned n = 0; n < 8; n++) {
            unsigned op = 0x3000 | d << 9 | n;
            uint8_t bytes[] = {(uint8_t)(op >> 8), (uint8_t)op};
            snprintf(text, sizeof(text), "move.w d%u, d%u", n, d);
            check(bytes, 2, text);
            op = 0xc140 | d << 9 | n;
            bytes[0] = op >> 8;
            bytes[1] = op;
            snprintf(text, sizeof(text), "exg.l d%u, d%u", d, n);
            check(bytes, 2, text);
            op = 0xb108 | d << 9 | n;
            bytes[0] = op >> 8;
            bytes[1] = op;
            snprintf(text, sizeof(text), "cmpm.b (a%u)+, (a%u)+", n, d);
            check(bytes, 2, text);
        }
    for (unsigned d = 0; d < 8; d++)
        for (unsigned imm = 0; imm < 256; imm += 17) {
            uint8_t bytes[] = {(uint8_t)(0x70 + 2 * d), (uint8_t)imm};
            snprintf(text, sizeof(text), "moveq #$%x, d%u", imm, d);
            check(bytes, 2, text);
        }
    static const char *const cc[] = {"ra", "sr", "hi", "ls", "cc", "cs", "ne", "eq",
                                     "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"};
    for (unsigned c = 0; c < 16; c++) {
        uint8_t bytes[] = {(uint8_t)(0x60 + c), 0x80};
        snprintf(text, sizeof(text), "b%s.b $f82", cc[c]);
        check(bytes, 2, text);
    }
    for (unsigned base = 0; base < 8; base++)
        for (unsigned ix = 0; ix < 8; ix++)
            for (unsigned scale = 0; scale < 4; scale++) {
                uint8_t bytes[] = {0x4e, (uint8_t)(0xb0 + base), (uint8_t)(ix * 16 + 2 * scale), 0xf0};
                char index[30];
                snprintf(index, sizeof(index), "d%u.w", ix);
                if (scale)
                    snprintf(index + 4, sizeof(index) - 4, " * %u", 1u << scale);
                snprintf(text, sizeof(text), "jsr -$10(a%u, %s)", base, index);
                check(bytes, 4, text);
            }
}
int main(void) {
    for (size_t j = 0; j < sizeof(fixtures) / sizeof(*fixtures); j++) {
        const char *s = fixtures[j].hex;
        unsigned n = (unsigned)strlen(s) / 2;
        uint8_t b[24];
        for (unsigned i = 0; i < n; i++) {
            unsigned v;
            assert(sscanf(s + 2 * i, "%2x", &v) == 1);
            b[i] = (uint8_t)v;
        }
        check(b, n, fixtures[j].text);
    }
    field_tests();
    const uint8_t reserved[][4] = {{0x4e, 0xb0, 0x01, 0x00}, {0x4e, 0xb0, 0x01, 0x14}, {0x4e, 0xb0, 0x01, 0x55},
                                   {0x4e, 0xb0, 0x01, 0xd2}, {0xee, 0xd0, 0x80, 0x00}, {0x06, 0xd0, 0x01, 0x00},
                                   {0x4e, 0x7a, 0x0f, 0xff}};
    for (size_t i = 0; i < sizeof(reserved) / 4; i++) {
        char text[80], expected[30];
        snprintf(expected, sizeof(expected), "dc.w $%02x%02x", reserved[i][0], reserved[i][1]);
        assert(pt_dis68k(reserved[i], 4, 0, text, sizeof text) == 2 && !strcmp(expected, text));
    }
    uint8_t wrap[] = {0x60, 0x04};
    char text[40];
    assert(pt_dis68k(wrap, 2, 0xfffffffc, text, sizeof text) == 2 && !strcmp(text, "bra.b $2"));
    printf("PASS: %u instruction fixtures and field combinations; all prefix lengths, bounded output, reserved encodings and PC wrap.\n",
           checks);
}
