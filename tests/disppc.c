/* SPDX-License-Identifier: GPL-2.0-or-later
 * Ptolemy's PowerPC disassembler: known encodings, reserved fields, and the table against itself.
 *   disppc            the checks
 *   disppc SEED N     N random fillings of every table row as "address word text" lines, for tools/test-disppc.py,
 *                     which assembles the text with GNU as and expects the same words back
 *   disppc -          "address word" lines (hex) from standard input, the same lines with the text added. */
#include "../src/disppc.c"
#include <assert.h>
#include <stdlib.h>
static void is(uint32_t word, uint32_t at, const char *want) {
    char text[80];
    pt_disppc(word, at, text, sizeof text);
    if (strcmp(text, want)) {
        fprintf(stderr, "%08x at %08x: \"%s\", expected \"%s\"\n", word, at, text, want);
        exit(1);
    }
}
static uint32_t free_bits(const PtPpcOp *e) {
    uint32_t bits = 0;
    for (const char *p = e->name; *p; p++)
        bits |= strchr("?&^*!+", *p) ? nd_disppc_bits(*p) : 0;
    for (const char *p = e->operands; *p; p++)
        bits |= nd_disppc_bits(*p);
    return bits;
}
int main(int argc, char **argv) {
    size_t rows = sizeof nd_disppc_table / sizeof *nd_disppc_table;
    if (argc == 2) {
        for (unsigned at, w; scanf("%x %x", &at, &w) == 2;) {
            char text[80];
            pt_disppc(w, at, text, sizeof text);
            printf("%08x %08x %s\n", at, w, text);
        }
        return 0;
    }
    if (argc == 3) {
        srand((unsigned)atoi(argv[1]));
        uint32_t at = 0x10000000;
        for (size_t k = 0; k < rows; k++)
            for (int n = atoi(argv[2]); n--; at += 4) {
                uint32_t r = (uint32_t)rand() << 16 ^ (uint32_t)rand(), bits = free_bits(&nd_disppc_table[k]);
                uint32_t w = nd_disppc_table[k].value | (r & bits);
                if (w & 2 && bits & 2) /* an absolute branch: a target the linker takes as a constant */
                    w &= ~(bits & 0x02008000);
                char text[80];
                pt_disppc(w, at, text, sizeof text);
                printf("%08x %08x %s\n", at, w, text);
            }
        return 0;
    }
    /* A function's prologue and epilogue, loads and stores, compares and branches. */
    is(0x7c0802a6, 0, "mflr r0");
    is(0x9421ffb0, 0, "stwu r1,-80(r1)");
    is(0x90010058, 0, "stw r0,88(r1)");
    is(0xbf410008, 0, "stmw r26,8(r1)");
    is(0x80410014, 0, "lwz r2,20(r1)");
    is(0x7c0803a6, 0, "mtlr r0");
    is(0x7d8903a6, 0, "mtctr r12");
    is(0x4e800020, 0, "blr");
    is(0x4e800420, 0, "bctr");
    is(0x4e800421, 0, "bctrl");
    is(0x38600001, 0, "li r3,1");
    is(0x3c60ffff, 0, "lis r3,-1");
    is(0x3863ffff, 0, "addi r3,r3,-1");
    is(0x7c7f1b78, 0, "mr r31,r3");
    is(0x7c642b78, 0, "or r4,r3,r5");
    is(0x60000000, 0, "nop");
    is(0x60630001, 0, "ori r3,r3,0x1");
    is(0x5463056a, 0, "rlwinm r3,r3,0,21,21");
    is(0x5463056b, 0, "rlwinm. r3,r3,0,21,21");
    is(0x2c000000, 0, "cmpwi cr0,r0,0");
    is(0x2b830010, 0, "cmplwi cr7,r3,0x10");
    is(0x7f832000, 0, "cmpw cr7,r3,r4");
    is(0x48000000, 0x0001ee14, "b 0x0001ee14");
    is(0x4bfffff1, 0x00001000, "bl 0x00000ff0");
    is(0x48000102, 0x00001000, "ba 0x00000100");
    is(0x4082ffe8, 0x00426a30, "bne cr0,0x00426a18");
    is(0x419e0008, 0x00001000, "beq cr7,0x00001008");
    is(0x4200fff8, 0x00001000, "bdnz 0x00000ff8");
    is(0x4d820020, 0, "beqlr cr0");
    is(0x41be000c, 0x00014018, "beq+ cr7,0x00014024"); /* the y bit: against the default prediction, here forward */
    is(0x40a1fff8, 0x00001000, "ble- cr0,0x00000ff8");
    is(0x4da20020, 0, "beqlr+ cr0");
    is(0x41c20008, 0x00001000, "bc 14,2,0x00001008"); /* a POWER4 hint: no simplified form */
    is(0x7d708120, 0, "mtocrf 0x8,r11");
    is(0x7c0325ec, 0, "dcba r3,r4");
    is(0x7c6802a6, 0, "mflr r3");
    is(0x7c6c42e6, 0, "mftb r3");
    is(0x7c6d42e6, 0, "mftbu r3");
    is(0x7c6e42e6, 0, ".long 0x7c6e42e6"); /* no such time base register */
    is(0x1023128c, 0, "vspltw v1,v2,3");
    is(0x1027128c, 0, ".long 0x1027128c"); /* vspltw with a reserved bit of its element number */
    is(0x7c7a02a6, 0, "mfspr r3,26");
    is(0x7c7b03a6, 0, "mtspr 27,r3");
    is(0x7c0004ac, 0, "sync");
    is(0x4c00012c, 0, "isync");
    is(0x4c000064, 0, "rfi");
    is(0x44000002, 0, "sc");
    is(0x7c600124, 0, "mtmsr r3");
    is(0x7c0006ac, 0, "eieio");
    is(0x7c8000a6, 0, "mfmsr r4");
    is(0x7c64012d, 0, "stwcx. r3,r4,r0");
    is(0x7c601828, 0, "lwarx r3,0,r3");
    is(0x7c64282e, 0, "lwzx r3,r4,r5");
    is(0x7c642a14, 0, "add r3,r4,r5");
    is(0x7c642e15, 0, "addo. r3,r4,r5");
    is(0x7c6400d0, 0, "neg r3,r4");
    is(0x7c641e70, 0, "srawi r4,r3,3");
    is(0x7c0007ec, 0, "dcbz 0,r0");
    is(0xc8230008, 0, "lfd f1,8(r3)");
    is(0xfc22182a, 0, "fadd f1,f2,f3");
    is(0xfc2220fa, 0, "fmadd f1,f2,f3,f4");
    is(0xec2200f2, 0, "fmuls f1,f2,f3");
    is(0xfc011000, 0, "fcmpu cr0,f1,f2");
    is(0xfdfe058e, 0, "mtfsf 0xff,f0");
    is(0x7c43209c, 0, ".long 0x7c43209c");
    is(0x10221cc4, 0, "vxor v1,v2,v3");
    is(0x7c2320ce, 0, "lvx v1,r3,r4");
    is(0x102328ee, 0, "vmaddfp v1,v3,v3,v5");
    is(0x10221c06, 0, "vcmpequb. v1,v2,v3");
    is(0x1030038c, 0, "vspltisw v1,-16");
    is(0x1022192c, 0, "vsldoi v1,v2,v3,4");
    is(0x10000604, 0, "mfvscr v0");
    /* Reserved fields that are not zero are not the instruction. */
    is(0x4c000065, 0, ".long 0x4c000065"); /* rfi with LK */
    is(0x7c2004ac, 0, ".long 0x7c2004ac"); /* sync with rD */
    is(0x7c600125, 0, ".long 0x7c600125"); /* mtmsr with Rc */
    is(0x10221d2c, 0, ".long 0x10221d2c"); /* vsldoi with bit 21 */
    is(0x00000000, 0, ".long 0x00000000");
    is(0xe8010010, 0, ".long 0xe8010010"); /* ld r0,16(r1): 64-bit, not in the table yet */
    /* Every row decodes from its own fixed bits (to itself or to a simplified form that comes earlier), and no two
     * rows are the same pattern. */
    for (size_t k = 0; k < rows; k++) {
        char text[80];
        assert(pt_disppc(nd_disppc_table[k].value, 0, text, sizeof text));
        assert(!(nd_disppc_table[k].value & free_bits(&nd_disppc_table[k])));
        for (size_t j = 0; j < k; j++)
            assert(nd_disppc_table[j].value != nd_disppc_table[k].value ||
                   free_bits(&nd_disppc_table[j]) != free_bits(&nd_disppc_table[k]));
    }
    printf("PASS: PowerPC disassembler, %zu rows\n", rows);
}
