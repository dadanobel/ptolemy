/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_VSA100_PIXEL_H
#define PT_VSA100_PIXEL_H
/* Shared by the VSA-100 pixel pipeline sources: register names as word offsets, and the per-pixel helpers. */
#include "pt_vsa100.h"
#include "pt_vsa100_pipe.h"
enum {
    PATH = 0x41,
    FOG,
    ALPHA,
    FBZ,
    LFB,
    CLIPX,
    CLIPY,
    NOP,
    FILL,
    SWAP,
    FOG_COLOR,
    ZA,
    KEY,
    RANGE,
    USER_IRQ,
    STIPPLE,
    COLOR0,
    COLOR1,
    PIX_IN,
    CHROMA_FAIL,
    DEPTH_FAIL,
    ALPHA_FAIL,
    PIX_OUT,
    FOG_TABLE,
    RENDER = 0x78,
    STENCIL,
    ST_OP,
    COLOR_BASE,
    COLOR_STRIDE,
    AUX_BASE,
    AUX_STRIDE,
    ST_FAIL,
    CLIPX1,
    CLIPY1,
    COMBINE,
    SLI,
    AA,
    CHIPMASK,
    DESKTOP,
    PENDING = 0x93,
    OVERLAY_L,
    OVERLAY_R,
    HISTORY,
    TRI_COUNT,
    SETUP,
    VX,
    VY,
    ARGB,
    RED,
    GREEN,
    BLUE,
    ALPHA_V,
    Z_V,
    W_V,
    W0_V,
    S0_V,
    T0_V,
    W1_V,
    S1_V,
    T1_V,
    DRAW,
    BEGIN
};
static inline void pt_vsa_count(PtVsa100 *v, unsigned reg) {
    v->r3[reg] = (v->r3[reg] + 1) & 0xffffff;
}
/* Whether the pixel pipeline can run with the registers as they stand (raster: the checks for drawing triangles too); 0
 * with the refused register noted. */
int pt_vsa_pixel_state(PtVsa100 *, int);
/* Where pixel (x, y) of a buffer lies in the memory (base and stride registers, bytes per pixel, sliCtrl): linear
 * or tiled (section 8.24); 0 outside the memory. */
int pt_vsa_addr(uint32_t base, uint32_t stride, unsigned n, uint32_t sli, int x, int y, unsigned *out);
/* The registers the pipeline reads, as one record. */
void pt_vsa_state(const PtVsa100 *, PtVsaState *);
/* One pixel: x, y, iterated colour, texture colour, Z, W with 32 fraction bits, 1 for an LFB write. 0: outside the
 * memory. The record follows the rotating stipple. */
int pt_vsa_fragment(PtVsa100 *, PtVsaState *, int, int, uint32_t, uint32_t, unsigned, int64_t, int);
/* A triangle for the batch of the card's GPU path (vsa100_gpu.c); 0: the caller draws it itself, the batch is in
 * the memory. */
int pt_vsa_gpu_triangle(PtVsa100 *, const PtVsaTri *, const PtVsaState *);
/* A fastfill (fastfillCMD) of the clip rectangle: the colour buffer (fbzMode bit 9) and the depth buffer (bit 10,
 * stencil with it), dithered as the card does; 0: a state the model refuses. */
int pt_vsa_fill(PtVsa100 *, unsigned);
int pt_vsa_3d_lfb(PtVsa100 *, uint32_t, unsigned, int, uint32_t *);
#endif
