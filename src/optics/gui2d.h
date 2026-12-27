/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_GUI2D_H
#define PT_GUI2D_H
/* The reference Radeon 2D engine (GUI): the register-driven operations that blit() in frontend.c does not do itself -
 * raster operations, pattern brushes, clipping, colour compare, write masks - run on host copies of the rectangles. */
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *bytes;
    size_t size;
    int big_endian;
} PtGui2dMemory;
typedef struct {
    int x, y, width, height;
} PtGui2dRect;
typedef struct {
    uint32_t offset, pitch, tile;
} PtGui2dSurface;
typedef struct {
    PtGui2dSurface dst, src, def;
    uint32_t datatype, mix, direction, brush_xy, brush[64], brush_fg, brush_bg, src_fg, src_bg;
    uint32_t write_mask, cmp, cmp_src, cmp_dst, cmp_mask; /* in effect: the registers under GMC bits 28 and 30 */
    uint32_t gmc, cmp_reg, write_mask_reg, cmp_mask_reg;   /* as written */
    int cmp_live; /* CLR_CMP_CNTL written after the last GMC with bit 28: its functions in effect */
    uint32_t dst_xy, src_xy, extent, clip_tl, clip_br, src_br, default_br;
    uint32_t *host; /* Caller-owned staging, in register words; disjoint from VRAM. */
    size_t capacity, needed, used;
} PtGui2d;
void pt_gui2d_init(PtGui2d *, uint32_t *staging, size_t words);
/* One decoded 32-bit register write. A nonempty dirty box describes committed pixel changes.
 * A host command commits only once its whole stream is present. Keep VRAM and staging stable until then. */
int pt_gui2d_write(PtGui2d *, PtGui2dMemory, unsigned reg, uint32_t value, PtGui2dRect *dirty);
#endif
