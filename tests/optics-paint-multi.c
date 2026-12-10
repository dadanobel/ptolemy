/* SPDX-License-Identifier: GPL-2.0-or-later */
/* CNTL_PAINT_MULTI (packet3 0x9A) as the Radeon 9000 driver clears a GL colour buffer (u378): solid-colour fills of
 * clipped rectangles, then WAIT_FOR_IDLE (0x26) taken without a refusal. Then as Jaguar's window server fills its
 * desktop (u497): no GMC bit 1, the destination is DEFAULT_PITCH_OFFSET and DST_PITCH_OFFSET stays as it was. */
#include "frontend.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void wr(PtRadeon *d, unsigned a, uint32_t v) {
    uint8_t b[4];
    for (unsigned k = 0; k < 4; k++)
        b[k] = (uint8_t)(v >> (k * 8));
    assert(!pt_radeon_mmio(d, a, b, 4, 1));
}
static void word(PtRadeon *d, unsigned i, uint32_t v) {
    uint8_t b[4];
    for (unsigned k = 0; k < 4; k++)
        b[k] = (uint8_t)(v >> (k * 8));
    assert(optics_frontend_gpu_write(d, 0x800000 + 4 * i, b, 4));
}
int main(void) {
    static uint8_t ram[4096];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}};
    PtRadeon *d;
    assert(!pt_radeon_create(&d, &c));
    enum { DST = 0x900000, PITCH = 512, ROWS = 16 };
    const uint32_t colour = 0xff1a334du;
    uint8_t *got = malloc(PITCH * ROWS), *want = malloc(PITCH * ROWS);
    assert(got && want);
    memset(want, 0xa5, PITCH * ROWS);
    assert(optics_frontend_gpu_write(d, DST, want, PITCH * ROWS));
    static const unsigned rect[2][4] = {{2, 3, 5, 4}, {120, 1, 20, 2}}; /* the second one past the clip at x = 128 */
    for (unsigned r = 0; r < 2; r++)
        for (unsigned y = rect[r][1]; y < rect[r][1] + rect[r][3]; y++)
            for (unsigned x = rect[r][0]; x < rect[r][0] + rect[r][2] && x < 128; x++)
                for (unsigned k = 0; k < 4; k++) /* a brush colour lands as the card's big-endian pixel */
                    want[y * PITCH + x * 4 + k] = (uint8_t)(colour >> (24 - 8 * k));
    static const uint32_t pkt[] = {0xc0089a00, 0x02f036da, (PITCH / 64) << 22 | DST >> 10, 0, 128u << 16 | 128u, colour,
                                   2u << 16 | 3u, 5u << 16 | 4u, 120u << 16 | 1u, 20u << 16 | 2u, 0xc0002600, 0x11111111};
    for (unsigned i = 0; i < sizeof pkt / sizeof *pkt; i++)
        word(d, i, pkt[i]);
    wr(d, 0x700, 0x800000);
    wr(d, 0x704, 9);
    wr(d, 0x714, sizeof pkt / sizeof *pkt);
    assert(optics_frontend_gpu_read(d, DST, got, PITCH * ROWS));
    for (unsigned i = 0; i < PITCH * ROWS; i++)
        if (got[i] != want[i]) {
            fprintf(stderr, "byte %u (row %u, x %u): %02x, want %02x\n", i, i / PITCH, i % PITCH / 4, got[i], want[i]);
            assert(0);
        }
    OpticsFrontendStats stats;
    optics_frontend_stats(d, &stats);
    assert(stats.blits == 2 && !stats.blits_refused && !stats.packets_refused);
    const uint32_t colour2 = 0x00426badu;
    wr(d, 0x16e0, (PITCH / 64) << 22 | DST >> 10); /* DEFAULT_PITCH_OFFSET */
    wr(d, 0x142c, 0x40);                           /* DST_PITCH_OFFSET: elsewhere */
    static const uint32_t pkt2[] = {0xc0039a00, 0x52f036d0, 0x00426bad, 0u << 16 | 8u, 4u << 16 | 1u};
    for (unsigned i = 0; i < sizeof pkt2 / sizeof *pkt2; i++)
        word(d, sizeof pkt / sizeof *pkt + i, pkt2[i]);
    wr(d, 0x714, sizeof pkt / sizeof *pkt + sizeof pkt2 / sizeof *pkt2);
    for (unsigned x = 0; x < 4; x++)
        for (unsigned k = 0; k < 4; k++)
            want[8 * PITCH + x * 4 + k] = (uint8_t)(colour2 >> (24 - 8 * k));
    assert(optics_frontend_gpu_read(d, DST, got, PITCH * ROWS) && !memcmp(got, want, PITCH * ROWS));
    uint8_t held[4];
    assert(!pt_radeon_mmio(d, 0x142c, held, 4, 0) && held[0] == 0x40 && !held[1] && !held[2] && !held[3]);
    optics_frontend_stats(d, &stats);
    assert(stats.blits == 3 && !stats.blits_refused && !stats.packets_refused);
    pt_radeon_close(d);
    free(got);
    free(want);
    puts("PASS: PAINT_MULTI solid fills with the clip, colour bytes, WAIT_FOR_IDLE taken, default destination");
    return 0;
}
