/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The fast linear frame buffer (vsa100.c, pt_vsa100_view): two cards get the same random registers, triangles in
 * batches, fills and frame buffer accesses. One answers every access of BAR1 through pt_vsa100_mmio, as a trap
 * does. The other has a view on a board double that keeps a protection for each granule: an access the protection
 * forbids goes to pt_vsa100_view_fault as the CPU's fault would, and only if that declines, through pt_vsa100_mmio.
 * Whatever the guest reads must be equal at once, the whole memory at every check. BAR1 is read and written under
 * all four byte swizzles of miscInit1, as bytes, halves and words, where the batches draw and elsewhere. Then the
 * parts that are not plain memory: the tiled aperture, a command FIFO in the card's memory (its words are counted
 * one by one), a write the other chip takes as well. And a command FIFO that software bumps: its granules are lent
 * to the CPU and stay open, the reader takes the words from the view. */
#include "pt_vsa100_gpu.h"
#include "pt_vsa100_pair.h"
#include "vsa100_pixel.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    AUX_AT = 0x100000,
    SECOND = 0x200000,
    COMPARE = 0x400000,
    BAR1 = 256u << 20,
    G = PT_VSA_VIEW_GRANULE
};
static PtVsa100 card[2], other; /* the view, the traps; the second chip of the view's pair */
static PtVsa100Pair pair;
static uint8_t ram[2][PT_VSA_RAM], other_ram[PT_VSA_RAM], *view, access_of[BAR1 / G];
static unsigned open_granules, through_view, trapped;
static int protect(void *ctx, uint32_t offset, uint32_t bytes, unsigned access) {
    (void)ctx;
    assert(offset % G == 0 && bytes == G && offset < BAR1 && (access == 0 || access == 1 || access == 3));
    open_granules += (access != 0) - (access_of[offset / G] != 0);
    access_of[offset / G] = (uint8_t)access;
    return 0;
}
/* A call that works on the card with the view: afterwards what the CPU wrote is in the card's memory, and every
 * granule still open shows the card's memory as it is (a write closes the granules over the bytes it can change:
 * pt_vsa100_mmio, raw_lfb); the map of open granules agrees with the list. */
static int model(unsigned bar, uint32_t a, unsigned n, int wr, uint32_t *w) {
    int rc = pt_vsa100_mmio(&card[0], bar, a, n, wr, w);
    unsigned marked = 0;
    for (unsigned g = 0; g < PT_VSA_RAM / G; g++)
        marked += card[0].view.open[g] != 0;
    unsigned lent = 0, counted = 0;
    for (unsigned g = 0; g < PT_VSA_RAM / G; g++)
        if (card[0].view.lent[g]) { /* wholly a bumped or a counted FIFO, open for writing, under no ordinary granule */
            uint32_t off = card[0].view.lent[g] & ~(G - 1u), c = card[0].view.lent[g] & 8;
            assert(access_of[off / G] == 3 && !card[0].view.open[g] &&
                   (c ? pt_vsa100_fifo_counts(&card[0], g * G, G) : pt_vsa100_fifo_lends(&card[0], g * G, G)));
            lent++;
            counted += !!c;
        }
    assert(marked == card[0].view.held && lent == card[0].view.lends && open_granules == card[0].view.held + lent &&
           counted == card[0].view.counted);
    assert(!card[0].view.dirty); /* none the CPU wrote is left open */
    for (unsigned i = 0; i < card[0].view.held; i++) {
        uint32_t off = card[0].view.granule[i].offset, at = card[0].view.granule[i].physical;
        unsigned lane = card[0].view.granule[i].lane;
        assert(!card[0].view.granule[i].written && card[0].view.open[at / G] == i + 1);
        for (unsigned k = 0; k < G; k++)
            assert(view[off + k] == card[0].ram[at + (k ^ lane)]);
    }
    return rc;
}
/* An access of the guest's CPU to BAR1 of the card with the view. 1 through the view, 0 trapped. */
static int cpu(uint32_t a, unsigned n, int wr, uint32_t *w) {
    for (unsigned turn = 0; !(access_of[a / G] & (wr ? 2 : 1)); turn++) {
        int r = pt_vsa100_pair_view_fault(&pair, a, wr);
        assert(turn < 2 && r != 2 && r >= 0);
        if (!r) {
            assert(model(1, a, n, wr, w) == 1);
            trapped++;
            return 0;
        }
    }
    for (unsigned i = 0; i < n; i++)
        if (wr)
            view[a + i] = (uint8_t)(*w >> 8 * i);
        else
            *w = i ? *w | (uint32_t)view[a + i] << 8 * i : view[a];
    unsigned written = 0;
    for (unsigned i = 0; i < card[0].view.held; i++)
        written += card[0].view.granule[i].written;
    assert(written == card[0].view.dirty);
    through_view++;
    return 1;
}
static int both(unsigned reg, uint32_t value) {
    uint32_t w[2] = {value, value};
    int rc[2] = {model(0, 0x200000 + reg * 4, 4, 1, &w[0]),
                 pt_vsa100_mmio(&card[1], 0, 0x200000 + reg * 4, 4, 1, &w[1])};
    assert(rc[0] == rc[1]);
    return rc[0];
}
static void issue(unsigned reg, uint32_t value, int *ok) {
    ok[0] = ok[1] = both(reg, value) == 1;
}
static void y_origin(uint32_t value) {
    pt_vsa100_view_reclaim(&card[0]);
    card[0].io[4] = card[1].io[4] = value;
}
#include "vsa100-random.h"
static void read_both(unsigned bar, uint32_t address, unsigned n) {
    uint32_t w[2] = {0, 0};
    int rc = pt_vsa100_mmio(&card[1], bar, address, n, 0, &w[1]);
    if (bar == 1)
        cpu(address, n, 0, &w[0]);
    else
        assert(model(bar, address, n, 0, &w[0]) == rc);
    assert(bar == 0 || rc == 1);
    if (w[0] != w[1]) {
        fprintf(stderr, "read of BAR%u %08x (%u): %08x, trapped %08x\n", bar, address, n, w[0], w[1]);
        abort();
    }
}
static void write_both(unsigned bar, uint32_t address, unsigned n, uint32_t value) {
    uint32_t w[2] = {value, value};
    int rc = pt_vsa100_mmio(&card[1], bar, address, n, 1, &w[1]);
    if (bar == 1) {
        assert(rc == 1);
        cpu(address, n, 1, &w[0]);
    } else
        assert(model(bar, address, n, 1, &w[0]) == rc);
}
/* An address of BAR1: a pixel near the last triangle in the colour or the aux buffer, or anywhere in the first
 * megabytes; under one of the four swizzles when miscInit1 has them on, as a byte, a half or a word. */
static uint32_t somewhere(unsigned *n) {
    PtVsaState s;
    pt_vsa_state(&card[1], &s);
    unsigned aux = rnd() & 1, at = rnd() % COMPARE;
    int x = last_x + (int)(rnd() % 25) - 12, y = last_y + (int)(rnd() % 25) - 12;
    if (pick(70) && !pt_vsa_addr(card[1].r3[aux ? AUX_BASE : COLOR_BASE], card[1].r3[aux ? AUX_STRIDE : COLOR_STRIDE],
                                 pt_vsa_bytes(s.render), 0, x, pt_vsa_row(&s, y, s.fbz & (1u << 17)), &at))
        at = rnd() % COMPARE;
    *n = 1u << rnd() % 3;
    return ((at + rnd() % 4) & ~(*n - 1)) | (card[1].io[5] & (1u << 22) ? (rnd() & 3u) << 26 : 0);
}
static void whole(unsigned n) {
    static const unsigned regs[] = {PIX_IN, CHROMA_FAIL, DEPTH_FAIL, ALPHA_FAIL, PIX_OUT, ST_FAIL, TRI_COUNT, STIPPLE};
    pt_vsa100_view_reclaim(&card[0]);
    pt_vsa100_view_unlend(&card[0]);
    assert(!open_granules);
    for (unsigned i = 0; i < 2; i++)
        pt_vsa100_gpu_flush(&card[i]);
    for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; i++)
        assert(card[0].r3[regs[i]] == card[1].r3[regs[i]]);
    if (memcmp(ram[0], ram[1], PT_VSA_RAM))
        for (unsigned i = 0; i < PT_VSA_RAM; i++)
            if (ram[0][i] != ram[1][i]) {
                fprintf(stderr, "case %u: memory %06x: %02x, trapped %02x\n", n, i, ram[0][i], ram[1][i]);
                abort();
            }
}
/* The two memories outside [from, to), with no granule taken back: there the words of a lent FIFO that have run. */
static void whole_but(uint32_t from, uint32_t to) {
    for (unsigned i = 0; i < 2; i++)
        pt_vsa100_gpu_flush(&card[i]);
    assert(!memcmp(ram[0], ram[1], from) && !memcmp(ram[0] + to, ram[1] + to, PT_VSA_RAM - to));
}
int main(int argc, char **argv) {
    unsigned cases = argc > 1 ? (unsigned)atoi(argv[1]) : 6000, n = 0;
    assert((view = calloc(BAR1, 1)));
    for (unsigned i = 0; i < 2; i++) {
        uint32_t command = 2, apertures = 0x15; /* BAR1 of 256 MiB, as the Mac sets it */
        assert(pt_vsa100_init(&card[i], ram[i], PT_VSA_RAM, NULL, 0, NULL, 0) == 1);
        assert(pt_vsa100_config(&card[i], 4, 4, 1, &command) == 1 &&
               pt_vsa100_config(&card[i], 0x48, 1, 1, &apertures) == 1);
        assert(pt_vsa100_gpu_attach(&card[i], NULL));
        card[i].tile_compare = 0xffff; /* the whole frame buffer aperture is plain memory */
    }
    assert(pt_vsa100_init(&other, other_ram, PT_VSA_RAM, NULL, 0, NULL, 0) &&
           pt_vsa100_pair_attach(&pair, &card[0], &other));
    card[1].strap1 = card[0].strap1, card[1].pci[0x40 / 4] = card[0].pci[0x40 / 4]; /* what the pair set */
    for (unsigned a = 0; a < COMPARE; a++)
        ram[0][a] = ram[1][a] = (uint8_t)rnd();
    pt_vsa100_view(&card[0], view, BAR1, protect, NULL);
    for (; n < cases; n++) {
        if (n == cases / 2)
            card[0].view.read_only = 1; /* the second half: a read-only view (b6-c280), the writes trapped */
        if (n % 16 == 0)
            state();
        if (n % 400 == 0) /* miscInit1: the swizzles off, then on with the two address bits at 27:26 */
            write_both(0, 0x14, 4, (card[1].io[5] & ~(7u << 20)) | (n % 800 ? 6u << 20 : 0));
        int ok[2] = {1, 1};
        if (pick(40)) {
            both(SETUP, (rnd() & 0xff) | (pick(30) ? 1u << 16 : 0) | (pick(30) ? 1u << 17 : 0) | (rnd() & 1) << 18);
            for (unsigned k = 0; k < 3 + rnd() % 3 && ok[0]; k++)
                setup_vertex(!k, ok);
        } else
            direct_triangle(ok);
        unsigned what = rnd() % 100, bytes;
        if (what < 45) /* the CPU reads and writes the frame buffer, with nothing else in between */
            for (unsigned k = 0; k < 40; k++) {
                uint32_t a = somewhere(&bytes);
                if (pick(40))
                    write_both(1, a, bytes, rnd() << 16 ^ rnd());
                else
                    read_both(1, a, bytes);
            }
        else if (what < 55)
            read_both(0, 0x200000 + (PIX_IN + rnd() % 5) * 4, 4);
        else if (what < 62)
            both(FILL, rnd() & 1);
        else if (what < 68) { /* the 3D frame buffer path writes pixels */
            both(LFB, (rnd() & 0x7f00) | (pick(50) ? 256 : 0) | (rnd() % 3 == 0 ? 5 : rnd() & 1));
            write_both(0, 0x1000000 + (rnd() % 100 * 2048 + rnd() % 200) * 4, 4, rnd() << 16 ^ rnd());
        }
        if (n % 64 == 63)
            whole(n);
    }
    whole(n);
    /* Granules opened by reads near a triangle, then the next triangle taken into the open batch over them, then the
     * same pixels read again: the read sees the triangle (before, a read through a granule still open saw the memory
     * from before it; the trapping card's read flushed the batch). Its own random numbers: the sections after it
     * draw the ones they did. */
    uint64_t kept = seed;
    for (unsigned k = 0, at[8], size[8]; k < 1500; k++, n++) {
        int ok[2] = {1, 1};
        if (k % 16 == 0)
            state();
        direct_triangle(ok);
        for (unsigned i = 0; i < 8; i++) {
            at[i] = somewhere(&size[i]);
            read_both(1, at[i], size[i]);
        }
        direct_triangle(ok);
        for (unsigned i = 0; i < 8; i++)
            read_both(1, at[i], size[i]);
        if (k % 64 == 63)
            whole(n);
    }
    whole(n);
    seed = kept;
    /* plain memory all of it: next to no traps in the first half; the second half's writes trap (read-only) */
    printf("vsa100-view: read-only half: %u accesses through the view, %u trapped\n", through_view, trapped);
    assert(through_view > 2 * trapped && through_view > cases / 2 && trapped > cases / 8);
    /* A pixel read, written and read again where the view is read-only (QuickDraw on the screen): the write traps
     * and shows in the granule, which stays open - two faults for two granules, under each byte order of BAR1. */
    uint32_t misc = card[1].io[5];
    write_both(0, 0x14, 4, (misc & ~(7u << 20)) | 6u << 20);
    for (unsigned k = 0, faults = 0; k < 800; k++) {
        unsigned bytes = 1u << rnd() % 3, open = open_granules, t = trapped;
        uint32_t a = ((0x1e0000 + rnd() % (2 * G)) & ~(bytes - 1)) | k / 200 << 26;
        faults = k % 200 ? faults : 0;
        read_both(1, a, bytes);
        faults += open_granules > open;
        write_both(1, a, bytes, rnd() << 16 ^ rnd());
        assert(trapped == t + 1 && access_of[a / G] == 1);
        read_both(1, a ^ (rnd() & (G - 1) & ~(bytes - 1)), bytes);
        assert(trapped == t + 1 && faults <= 2);
    }
    write_both(0, 0x14, 4, misc);
    whole(n);
    card[0].view.read_only = 0;

    /* More granules than the list holds, then the calls that work on the card without an access of the guest's. */
    uint32_t w = 0x11223344, back = 0;
    for (unsigned k = 0; k < PT_VSA_VIEW_HELD + 90; k++) {
        write_both(1, COMPARE + k * G + 16, 4, w + k);
        assert(card[0].view.held && card[0].view.held <= PT_VSA_VIEW_HELD);
    }
    /* An idle service writes nothing and keeps them; a call that works on the card closes them. */
    assert(open_granules > 80 && pt_vsa100_service(&card[0], 1) == 0 && open_granules > 80);
    assert(pt_vsa100_config(&card[0], 0x3c, 1, 0, &back) == 1 && !open_granules);
    read_both(1, COMPARE + 16, 4);
    assert(open_granules == 1 && pt_vsa100_config(&card[0], 0x3c, 1, 0, &back) == 1 && !open_granules);
    whole(n);
    /* The tiled aperture (from 2 MiB after a reset) stays trapped; the granule below it is plain. */
    write_both(0, 0x14, 4, card[1].io[5] & ~(7u << 20));
    card[0].tile_compare = card[1].tile_compare = 0;
    unsigned before = trapped;
    write_both(1, SECOND, 4, w);
    read_both(1, SECOND, 4);
    assert(trapped == before + 2 && !access_of[SECOND / G]);
    write_both(1, SECOND - 4, 4, w);
    assert(trapped == before + 2 && access_of[(SECOND - 4) / G] == 3);
    /* A command FIFO in the card's memory: its granules trap, every word is counted, the packet runs. */
    enum {
        M = 0x80000,
        FIFO = 0x2000
    };
    static const uint32_t ring[][2] = {
            {0x20, FIFO >> 12}, {0x2c, FIFO}, {0x34, FIFO - 4}, {0x3c, FIFO - 4}, {0x24, 0x100}};
    for (unsigned i = 0; i < sizeof ring / sizeof ring[0]; i++)
        write_both(0, M + ring[i][0], 4, ring[i][1]);
    before = trapped;
    write_both(1, FIFO + 8, 4, 0x006400a0); /* out of order: a hole of two words */
    read_both(0, M + 0x48, 4);
    assert(model(0, M + 0x48, 4, 0, &back) == 1 && back == 2 && trapped == before + 1 && !access_of[FIFO / G]);
    write_both(1, FIFO, 4, 2 | 3u << 3);
    write_both(1, FIFO + 4, 4, 0x00050003);
    assert(pt_vsa100_service(&card[0], 1) == 1 && pt_vsa100_service(&card[1], 1) == 1);
    read_both(0, 0x100008, 4);
    assert(model(0, 0x100008, 4, 0, &back) == 1 && back == 0x00050003 && trapped == before + 3);
    write_both(1, FIFO + G, 4, w); /* the granule after the ring is plain again */
    assert(trapped == before + 3 && access_of[(FIFO + G) / G] == 3);
    whole(n);
    /* A command FIFO that software bumps (cmdBaseSize bit 10), 12 pages from 0x11000: the granules wholly inside
     * are lent to the CPU in the read-only view and stay open through bumps, services, register reads and the
     * calls that close the others; the two at its ends trap. Packets 2 with random 2D registers, their words
     * written in any order, run from the view exactly as from trapped writes. */
    enum {
        RING = 0x11000,
        PAGES = 12,
        WORDS = PAGES * 1024,
        INSIDE = 0x14000,
        OUTSIDE = 0x1c000
    };
    static const uint8_t plain2d[] = {0, 1, 17, 18, 19, 20, 22, 23}; /* clip0, clip1, srcFormat, srcSize, colours */
    card[0].view.read_only = 1;
    write_both(0, M + 0x24, 4, 0);
    write_both(0, M + 0x20, 4, RING >> 12);
    write_both(0, M + 0x2c, 4, RING);
    write_both(0, M + 0x24, 4, 0x500 | (PAGES - 1));
    unsigned at = 0, lent_words = 0, swizzle = 0, faults = 0;
    before = trapped;
    for (unsigned round = 0; round < 3000; round++) {
        if (round % 1000 == 500) { /* BAR1 under another byte swizzle: the granules change hands */
            swizzle = (swizzle + 1) & 3;
            write_both(0, 0x14, 4, (card[1].io[5] & ~(7u << 20)) | 6u << 20);
            assert(!card[0].view.lends);
        }
        unsigned packets = 1 + rnd() % 6, bumped = 0, words[64], count = 0, turned[4];
        /* mostly one address of BAR1 for the ring, now and then another of its four byte orders */
        uint32_t alias = card[1].io[5] & (1u << 22) ? (pick(90) ? swizzle : rnd() & 3) << 26 : 0;
        write_both(1, alias | 0x1ff000, 4, 0x03020100); /* where each byte of a word goes under this address */
        for (unsigned i = 0; i < 4; i++)
            turned[ram[1][0x1ff000 + i]] = i;
        for (unsigned k = 0; k < packets; k++) {
            uint32_t mask = 0;
            for (unsigned b = 0; b < sizeof plain2d; b++)
                mask |= pick(40) || (!mask && b + 1 == sizeof plain2d) ? 1u << plain2d[b] : 0;
            words[count++] = 2 | mask << 3;
            for (uint32_t m = mask; m; m &= m - 1)
                words[count++] = rnd() << 16 ^ rnd();
        }
        for (unsigned k = 0, junk = pick(20); k < count; k += !junk, junk = !junk && pick(20)) {
            /* any order, some words twice: nothing counts the writes, the card takes what is there at the bump */
            unsigned j = junk ? k + rnd() % (count - k) : k;
            uint32_t a = (RING + (at + j) % WORDS * 4) | alias, word = 0, lends = card[0].view.lends;
            for (unsigned i = 0; i < 4; i++) /* the bytes as this address of BAR1 turns them */
                word |= ((junk ? rnd() : words[j]) >> 8 * turned[i] & 255) << 8 * i;
            uint32_t same = word;
            int lent = cpu(a, 4, 1, &word), inside = (a & 0x3ffffff) >= INSIDE && (a & 0x3ffffff) < OUTSIDE;
            assert(lent == inside && (!lent || card[0].view.lent[(a & 0x3ffffff) / G]));
            lent_words += lent;
            faults += card[0].view.lends != lends;
            assert(pt_vsa100_mmio(&card[1], 1, a, 4, 1, &same) == 1);
        }
        if (pick(10)) { /* a trapped read before the bump: the granule goes back with the words not yet run */
            uint32_t a = RING + at * 4, r[2] = {0, 0};
            assert(model(1, a | alias, 4, 0, &r[0]) == 1 && pt_vsa100_mmio(&card[1], 1, a | alias, 4, 0, &r[1]) == 1 &&
                   r[0] == r[1] && !card[0].view.lent[a / G]);
        }
        at = (at + count) % WORDS, bumped = count;
        unsigned held = card[0].view.lends;
        write_both(0, M + 0x28, 4, bumped);
        while (pt_vsa100_service(&card[1], 7) | pt_vsa100_service(&card[0], 7)) {
        }
        assert(card[0].view.lends == held); /* open through the bump and the service */
        for (unsigned b = 0; b < sizeof plain2d; b++)
            assert(card[0].r2[2 + plain2d[b]] == card[1].r2[2 + plain2d[b]]);
        if (pick(10))
            read_both(0, M + 0x44, 4); /* cmdFifoDepth */
        if (pick(10)) /* a word of the ring read back: through the view where it is lent */
            read_both(1, (RING + rnd() % WORDS * 4) | alias, 4);
        if (pick(3)) { /* a trapped read of a lent word: what the CPU wrote is there, the granule went back */
            uint32_t a = INSIDE + rnd() % ((OUTSIDE - INSIDE) / 4) * 4, r[2] = {0, 0};
            assert(model(1, a, 4, 0, &r[0]) == 1 && pt_vsa100_mmio(&card[1], 1, a, 4, 0, &r[1]) == 1 && r[0] == r[1] &&
                   !card[0].view.lent[a / G]);
        }
        if (pick(3)) { /* a trapped write into one */
            uint32_t a = INSIDE + rnd() % ((OUTSIDE - INSIDE) / 4) * 4, r[2] = {rnd(), 0};
            r[1] = r[0];
            assert(model(1, a, 4, 1, &r[0]) == 1 && pt_vsa100_mmio(&card[1], 1, a, 4, 1, &r[1]) == 1 &&
                   !card[0].view.lent[a / G]);
        }
        if (round % 256 == 255) { /* the words that ran are in the card's memory, no granule taken back */
            unsigned lends = card[0].view.lends;
            whole_but(INSIDE, OUTSIDE);
            assert(card[0].view.lends == lends);
        }
    }
    printf("vsa100-view: bumped FIFO: %u words through lent granules, %u granules lent, %u writes trapped\n",
           lent_words, faults, trapped - before);
    assert(lent_words > 20000 && faults * 20 < lent_words && trapped - before < lent_words);
    /* The board maps BAR1 anew: every granule is back in the card's memory first. */
    assert(card[0].view.lends);
    pt_vsa100_view(&card[0], view, BAR1, protect, NULL);
    card[0].view.read_only = 1;
    assert(!open_granules && !memcmp(ram[0], ram[1], PT_VSA_RAM));
    /* Hole counting on (bit 10 off): the granules go back at once. Then the ring as F/A-18 Korea's Glide drives it:
     * written in order from the base, a JMP at the end, the room taken from the reader. The granules wholly inside
     * are lent all the same, and each trapped access and service first counts what the CPU wrote there
     * (pt_vsa100_fifo_harvest): every register read and every packet run is the trapped card's. Each packet sets
     * colorBack to its number. */
    back = 0;
    assert(cpu(INSIDE, 4, 1, &back) == 1 && pt_vsa100_mmio(&card[1], 1, INSIDE, 4, 1, &back) == 1 &&
           card[0].view.lends == 1);
    write_both(0, M + 0x24, 4, 0);
    assert(!card[0].view.lends && !card[0].view.counted && !access_of[INSIDE / G]);
    write_both(0, M + 0x2c, 4, RING);
    write_both(0, M + 0x34, 4, RING - 4);
    write_both(0, M + 0x3c, 4, RING - 4);
    write_both(0, M + 0x24, 4, 0x100 | (PAGES - 1));
    before = trapped;
    unsigned counted_words = 0, laps = 0;
    for (unsigned k = 1, ptr = RING; k < 30000; k++) {
        static const unsigned regs[] = {0x2c, 0x34, 0x3c, 0x44, 0x48};
        for (;;) { /* room for the packet and a JMP: the trapped card's reader is clear of them */
            uint32_t rp = card[1].cmd[8 + 3], depth = card[1].cmd[8 + 9];
            if ((!depth && rp == ptr) || (rp - ptr) % (WORDS * 4) >= 16)
                break;
            while (pt_vsa100_service(&card[1], 7) | pt_vsa100_service(&card[0], 7)) {
            }
        }
        if (ptr + 8 > RING + WORDS * 4 - 32) {
            uint32_t jump[2] = {3u << 3 | RING << 4, 3u << 3 | RING << 4};
            counted_words += cpu(ptr, 4, 1, &jump[0]);
            assert(pt_vsa100_mmio(&card[1], 1, ptr, 4, 1, &jump[1]) == 1);
            ptr = RING, laps++;
            continue;
        }
        uint32_t words[2] = {1u << 16 | (0x800u | 0x60 / 4) << 3 | 1, k};
        /* now and then the header after the word behind it, with the service running between (a driver may write
         * so; 64 harvests ran the header's marker as a packet) */
        int late = pick(10), trap = late && pick(2);
        for (unsigned j = 0; j < 2; j++) {
            unsigned i = late ? 1 - j : j;
            uint32_t word = words[i];
            if (trap && j) {
                /* the header trapped (the board not lending the granule again), counted at once with no granule
                 * lent, the word behind it - written through the granule before it went back - still to be
                 * counted: it was not, the depth stayed short of the packet and the reader waited for it */
                uint32_t r[2] = {0, 0};
                assert(model(1, ptr, 4, 0, &r[0]) == 1 && pt_vsa100_mmio(&card[1], 1, ptr, 4, 0, &r[1]) == 1);
                assert(r[0] == r[1]);
                assert(model(1, ptr, 4, 1, &word) == 1);
                trapped++;
            } else
                counted_words += cpu(ptr + 4 * i, 4, 1, &word);
            assert(pt_vsa100_mmio(&card[1], 1, ptr + 4 * i, 4, 1, &words[i]) == 1);
            for (unsigned s = 0; late && !j && s < 100; s++)
                pt_vsa100_service(&card[1], 7), pt_vsa100_service(&card[0], 7);
        }
        ptr += 8;
        if (pick(20))
            read_both(0, M + regs[rnd() % 5], 4);
        if (pick(25)) {
            while (pt_vsa100_service(&card[1], 7) | pt_vsa100_service(&card[0], 7)) {
            }
            assert(card[0].r2[0x60 / 4] == card[1].r2[0x60 / 4] && card[0].cmd[8 + 3] == card[1].cmd[8 + 3] &&
                   card[0].cmd[8 + 9] == card[1].cmd[8 + 9] && !card[0].fifo[0].fault && !card[1].fifo[0].fault);
        }
        if (pick(2)) { /* a trapped read of a lent word: counted first, the granule goes back */
            uint32_t a = INSIDE + rnd() % ((OUTSIDE - INSIDE) / 4) * 4, r[2] = {0, 0};
            assert(model(1, a, 4, 0, &r[0]) == 1 && pt_vsa100_mmio(&card[1], 1, a, 4, 0, &r[1]) == 1 && r[0] == r[1] &&
                   !card[0].view.lent[a / G]);
        }
    }
    while (pt_vsa100_service(&card[1], 7) | pt_vsa100_service(&card[0], 7)) {
    }
    printf("vsa100-view: counted FIFO: %u laps, %u words through lent granules, %u writes trapped\n", laps,
           counted_words, trapped - before);
    assert(card[0].r2[0x60 / 4] == 29999 && card[1].r2[0x60 / 4] == 29999 && laps > 3 && counted_words > 40000 &&
           trapped - before < counted_words / 2); /* the ends of the ring trap */
    write_both(0, M + 0x24, 4, 0);
    assert(!card[0].view.lends && !card[0].view.counted);
    /* The ring as Mac OS 9's 3dfx 2D driver drives it ('accl' 1): the room is read from cmdRdPtrL alone - above the
     * writer: up to it, else free to the end - and the wrap is a JMP bumped by itself. The words go through the lent
     * granules, up to a third of the ring a bump (a window's pixels), and nothing calls the service: the pair runs
     * what is bumped, or the writer, back at the base with the reader still there, is over words not run
     * (u758zzm8e). Each packet sets colorBack to its number; the other card is serviced after each bump. */
    write_both(0, M + 0x2c, 4, RING);
    write_both(0, M + 0x34, 4, RING - 4);
    write_both(0, M + 0x3c, 4, RING - 4);
    write_both(0, M + 0x24, 4, 0x500 | (PAGES - 1));
    before = lent_words;
    for (unsigned k = 1, ptr = RING, last = RING, words[2]; k < 40000; k++) {
        uint32_t rp = 0, bump, jump = 3u << 3 | RING << 4;
        if (ptr + 8 > RING + WORDS * 4 - 32) {
            write_both(1, ptr, 4, jump);
            words[0] = words[1] = bump = (ptr + 4 - last) / 4;
            assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + 0x28, 4, 1, &words[0]) == 1 &&
                   pt_vsa100_mmio(&card[1], 0, M + 0x28, 4, 1, &words[1]) == 1 && pt_vsa100_service(&card[1], bump));
            last = ptr = RING;
        }
        assert(model(0, M + 0x2c, 4, 0, &rp) == 1 && (rp > ptr ? rp - ptr : RING + WORDS * 4 - ptr) >= 8);
        words[0] = 1u << 16 | (0x800u | 0x60 / 4) << 3 | 1, words[1] = k;
        for (unsigned i = 0; i < 2; i++) {
            uint32_t word = words[i];
            lent_words += cpu(ptr + 4 * i, 4, 1, &word);
            assert(pt_vsa100_mmio(&card[1], 1, ptr + 4 * i, 4, 1, &words[i]) == 1);
        }
        ptr += 8;
        if (pick(1) || ptr - last > WORDS * 4 / 3) {
            words[0] = words[1] = bump = (ptr - last) / 4;
            assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + 0x28, 4, 1, &words[0]) == 1 &&
                   pt_vsa100_mmio(&card[1], 0, M + 0x28, 4, 1, &words[1]) == 1 && pt_vsa100_service(&card[1], bump));
            last = ptr;
            assert(card[0].r2[0x60 / 4] == k && card[1].r2[0x60 / 4] == k && !card[0].cmd[8 + 9] &&
                   !card[1].cmd[8 + 9]); /* colorBack; cmdFifoDepth0 */
        }
    }
    assert(!card[0].fifo[0].fault && lent_words - before > 40000);
    whole_but(INSIDE, OUTSIDE);
    write_both(0, M + 0x24, 4, 0);
    card[0].view.read_only = 0;
    whole(n);
    /* A write the second chip takes as well (it snoops BAR1) traps and reaches both; a read needs no trap. */
    uint32_t snoop = other.pci[0x40 / 4] | 1u << 11 | 1u << 13 | 1u << 14, on = 2,
             master = card[0].pci[0x40 / 4] | 1u << 11;
    uint32_t decode =
            4u << 14 | (card[0].pci[5] & ~(BAR1 - 1)) >> 22 << 18; /* the slave's window: 64 MiB at the master's BAR1 */
    assert(pt_vsa100_pair_config(&pair, 1, 4, 4, 1, &on) == 1 &&
           pt_vsa100_pair_config(&pair, 1, 0x40, 4, 1, &snoop) == 1 &&
           pt_vsa100_pair_config(&pair, 0, 0x40, 4, 1, &master) == 1 &&
           pt_vsa100_pair_config(&pair, 1, 0x48, 4, 1, &decode) == 1);
    assert(pt_vsa100_pair_view_fault(&pair, 0x30000, 0) == 1 && access_of[0x30000 / G] == 1);
    assert(pt_vsa100_pair_view_fault(&pair, 0x30000, 1) == 0 && access_of[0x30000 / G] == 1);
    assert(pt_vsa100_pair_mmio(&pair, 0, 1, 0x30000, 4, 1, &w) == 1 && !open_granules);
    assert(!memcmp(ram[0] + 0x30000, "\x44\x33\x22\x11", 4) && !memcmp(other_ram + 0x30000, "\x44\x33\x22\x11", 4));
    /* The same for a word of a bumped FIFO there: a read opens its granule for reading, the write traps (lent on a
     * read, the granule would take the word past the second chip). */
    write_both(0, M + 0x20, 4, 0x30000 >> 12);
    write_both(0, M + 0x24, 4, 0x500 | (PAGES - 1));
    assert(pt_vsa100_pair_view_fault(&pair, 0x34000, 0) == 1 && access_of[0x34000 / G] == 1 && !card[0].view.lends);
    assert(pt_vsa100_pair_view_fault(&pair, 0x34000, 1) == 0 &&
           pt_vsa100_pair_mmio(&pair, 0, 1, 0x34000, 4, 1, &w) == 1 &&
           !memcmp(ram[0] + 0x34000, "\x44\x33\x22\x11", 4) && !memcmp(other_ram + 0x34000, "\x44\x33\x22\x11", 4));
    /* A counted FIFO the slave has at the same place (SLI: the driver broadcasts its setup), driven as a driver drives
     * it: twelve pages from 0x49000 - its first and last granule trap, the two inside are lent though the slave
     * snoops - headers now and then after their word, the services between, trapped reads of lent words, JMPs at the
     * end. The master's harvest writes each word it counts into the slave's memory and counts it there
     * (PtVsa100.fifo_mirror): both chips run every packet, each setting colorBack to its number. */
    /* extra: the slave's ring a page larger (Glide's 4x FSAA under 3dfx's 1.04 driver: 255 and 256 pages) */
    for (unsigned extra = 0; extra < 2; extra++) {
        enum { CR = 0x49000, CPAGES = 12, CWORDS = CPAGES * 1024, CIN = 0x4c000, COUT = 0x54000 };
        static const uint32_t setup[][2] = {{0x24, 0}, {0x20, CR >> 12}, {0x2c, CR}, {0x34, CR - 4}, {0x3c, CR - 4},
                                            {0x24, 0x100 | (CPAGES - 1)}};
        for (unsigned i = 0; i < sizeof setup / sizeof setup[0]; i++) {
            uint32_t x = setup[i][1], y = setup[i][1] + (setup[i][0] == 0x24 && setup[i][1] ? extra : 0);
            assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + setup[i][0], 4, 1, &x) == 1 &&
                   pt_vsa100_mmio(&other, 0, M + setup[i][0], 4, 1, &y) == 1);
        }
        pair.mirror_fifos = 1;
        unsigned lent_now = 0, trapped_now = 0, laps2 = 0;
        for (uint32_t k = 1, ptr = CR; k < 20000; k++) {
            for (;;) { /* room for the packet and a JMP: both readers clear of them */
                uint32_t rp0 = card[0].cmd[8 + 3], d0 = card[0].cmd[8 + 9], rp1 = other.cmd[8 + 3],
                         d1 = other.cmd[8 + 9];
                if (((!d0 && rp0 == ptr) || (rp0 - ptr) % (CWORDS * 4) >= 16) &&
                    ((!d1 && rp1 == ptr) || (rp1 - ptr) % (CWORDS * 4) >= 16))
                    break;
                uint32_t poll = 0;
                assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + 0x44, 4, 0, &poll) == 1);
                pt_vsa100_pair_service(&pair, 14);
            }
            uint32_t words[3] = {1u << 16 | (0x800u | 0x60 / 4) << 3 | 1, k, 3u << 3 | CR << 4};
            unsigned at[3] = {ptr, ptr + 4, 0}, count = 2;
            if (ptr + 8 > CR + CWORDS * 4 - 32) {
                words[0] = words[2], at[0] = ptr, count = 1;
                ptr = CR, laps2++;
                k--;
            } else
                ptr += 8;
            int late = count == 2 && pick(10);
            for (unsigned j = 0; j < count; j++) {
                unsigned i = late ? 1 - j : j;
                uint32_t a = at[i], w = words[i];
                int r = (access_of[a / G] & 2) ? 2 : pt_vsa100_pair_view_fault(&pair, a, 1);
                assert(r >= 0);
                if (r) {
                    for (unsigned q = 0; q < 4; q++)
                        view[a + q] = (uint8_t)(w >> 8 * q);
                    lent_now++;
                } else {
                    assert(pt_vsa100_pair_mmio(&pair, 0, 1, a, 4, 1, &w) == 1);
                    trapped_now++;
                }
                for (unsigned t = 0; late && !j && t < 20; t++)
                    pt_vsa100_pair_service(&pair, 7);
            }
            if (pick(20)) {
                uint32_t poll = 0;
                assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + 0x44, 4, 0, &poll) == 1);
            }
            /* after the harvest (a trapped access), both chips have counted the same words */
            uint32_t probe = 0;
            assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + 0x48, 4, 0, &probe) == 1);
            for (unsigned r = 3; r <= 10; r++)
                if (r != 4 && r != 6 && r != 8 && card[0].cmd[8 + r] != other.cmd[8 + r]) {
                    fprintf(stderr, "mirror: packet %u: FIFO register %u %x / %x\n", k, r, card[0].cmd[8 + r],
                            other.cmd[8 + r]);
                    abort();
                }
            if (pick(2)) { /* a trapped read of a lent word: counted first, the granule goes back */
                uint32_t a = CIN + rnd() % ((COUT - CIN) / 4) * 4, r = 0;
                assert(pt_vsa100_pair_mmio(&pair, 0, 1, a, 4, 0, &r) == 1 && !card[0].view.lent[a / G]);
            }
            if (pick(25) || k == 19999) {
                for (unsigned t = 0; t < 4; t++) {
                    uint32_t poll = 0;
                    assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + 0x44, 4, 0, &poll) == 1);
                    while (pt_vsa100_pair_service(&pair, 64)) {
                    }
                }
                if (card[0].r2[0x60 / 4] != other.r2[0x60 / 4] || card[0].fifo[0].fault || other.fifo[0].fault) {
                    fprintf(stderr, "mirror: packet %u: colorBack %u / %u, rp %x / %x, depth %u / %u\n", k,
                            card[0].r2[0x60 / 4], other.r2[0x60 / 4], card[0].cmd[8 + 3], other.cmd[8 + 3],
                            card[0].cmd[8 + 9], other.cmd[8 + 9]);
                    abort();
                }
            }
        }
        assert(card[0].r2[0x60 / 4] == 19999 && other.r2[0x60 / 4] == 19999 && laps2 >= 3 &&
               lent_now > trapped_now && card[0].fifo_mirror == &other);
        printf("vsa100-view: a counted FIFO lent with the slave snooping (its ring %u page%s larger): %u laps, %u "
               "words lent, %u trapped\n", extra, extra == 1 ? "" : "s", laps2, lent_now, trapped_now);
        uint32_t off = 0;
        assert(pt_vsa100_pair_mmio(&pair, 0, 0, M + 0x24, 4, 1, &off) == 1 &&
               pt_vsa100_mmio(&other, 0, M + 0x24, 4, 1, &off) == 1);
    }
    pt_vsa100_view(&card[0], NULL, 0, NULL, NULL);
    assert(pt_vsa100_pair_view_fault(&pair, 0x30000, 0) == 0);
    printf("vsa100-view: %u cases; %u accesses of BAR1 through the view, %u trapped\n", n, through_view, trapped);
    puts("vsa100-view: pass");
    return 0;
}
