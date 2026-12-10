/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Voodoo Graphics reference, a coverage property apart from the register fixtures: a rectangle with integer
 * corners is cut into four triangles around a random interior point on the 1/16 grid (often exactly on pixel centres
 * and on diagonals through them). Every pixel centre inside belongs to exactly one triangle: the pixel counter must
 * equal the area and the frame must be covered without holes or spill. */
#include "pt_voodoo1.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static PtVoodoo1 card;
static uint8_t frame[PT_V1_RAM], texture[PT_V1_RAM];
static const uint32_t base = 0x9a000000;
static void wr(unsigned o, uint32_t v) { assert(pt_voodoo1_mmio(&card, base + o, 4, 1, &v) == PT_V1_OK); }
static uint32_t rd(unsigned o) { uint32_t v = 0; assert(pt_voodoo1_mmio(&card, base + o, 4, 0, &v) == PT_V1_OK); return v; }
static void flush(void) { while (pt_voodoo1_service(&card, 128)) {} }
static void tri(int ax, int ay, int bx, int by, int cx, int cy) {
    const int c[6] = {ax, ay, bx, by, cx, cy};
    for (unsigned i = 0; i < 6; i++) wr(8 + 4 * i, (uint32_t)c[i]);
    wr(0x080, (uint32_t)((long)(bx - ax) * (cy - ay) < (long)(by - ay) * (cx - ax)) << 31);
}
int main(void) {
    uint32_t v = base;
    assert(pt_voodoo1_init(&card, frame, sizeof frame, texture, sizeof texture));
    assert(pt_voodoo1_config(&card, 0x10, 4, 1, &v) == PT_V1_OK); v = 2;
    assert(pt_voodoo1_config(&card, 4, 2, 1, &v) == PT_V1_OK); v = 3;
    assert(pt_voodoo1_config(&card, 0x40, 4, 1, &v) == PT_V1_OK);
    wr(0x214, 10u << 4 | 8); wr(0x218, 150u << 11); wr(0x21c, 479u << 22); wr(0x20c, 480u << 16 | 639);
    wr(0x118, 640); wr(0x11c, 480); wr(0x110, 512); wr(0x020, 255u << 12); flush();
    srand(7);
    unsigned long total = 0;
    for (int n = 0; n < 3000; n++) {
        int w = 2 + rand() % 60, h = 2 + rand() % 60, x0 = rand() % 40, y0 = rand() % 40;
        int px = 16 * x0 + 1 + rand() % (16 * w - 1), py = 16 * y0 + 1 + rand() % (16 * h - 1);
        if (n % 3 == 0) px = 16 * (x0 + 1 + rand() % (w - 1)) + 8 * (rand() & 1), py = 16 * (y0 + 1 + rand() % (h - 1)) + 8 * (rand() & 1);
        int X0 = 16 * x0, Y0 = 16 * y0, X1 = 16 * (x0 + w), Y1 = 16 * (y0 + h);
        memset(frame, 0, 2048 * 2 * 128);
        wr(0x120, 1); flush();
        tri(X0, Y0, X1, Y0, px, py); tri(X1, Y0, X1, Y1, px, py); tri(X1, Y1, X0, Y1, px, py); tri(X0, Y1, X0, Y0, px, py);
        flush();
        uint32_t in = rd(0x14c);
        if (in != (uint32_t)(w * h)) { printf("FAIL case %d: %dx%d at %d,%d point %d/16,%d/16: %u pixels, area %d\n", n, w, h, x0, y0, px, py, in, w * h); return 1; }
        wr(0x114, 0); flush();
        for (int y = y0 ? y0 - 1 : 0; y <= y0 + h; y++)
            for (int x = x0 ? x0 - 1 : 0; x <= x0 + w; x++) {
                uint32_t pair = rd(0x400000 + 2048 * y + (x & ~1) * 2);
                int lit = (uint16_t)(pair >> (16 * (x & 1))) != 0, inside = x >= x0 && x < x0 + w && y >= y0 && y < y0 + h;
                if (lit != inside) { printf("FAIL case %d: pixel %d,%d lit %d inside %d\n", n, x, y, lit, inside); return 1; }
            }
        total += in;
    }
    printf("PASS: 3000 rectangles as triangle fans, %lu pixels, each exactly once\n", total);
}
