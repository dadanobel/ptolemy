/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Radeon 7500 (RV200) and the first Radeon (R100): the card Mac OS X 10.0 and 10.1 have a 3D driver for. Its 3D state
 * is the R200's ancestor, so a draw is handed to the R200 translator (r200.h): the R100 register file is rewritten as
 * the R200 register file that translator reads, the TCL vector and scalar state is filed under the R200's indices, and
 * the packet's vertex format becomes SE_VTX_FMT_0/1. What differs and is rewritten: the vertex format word in the
 * packet, SE_COORD_FMT and the viewport bits of SE_CNTL (SE_VTE_CNTL), stipple and pattern enables in PP_CNTL
 * (RE_CNTL), one combiner word a unit for colour and one for alpha (PP_TXCBLEND/PP_TXABLEND at 0x1c60 + 0x18n), the
 * TCL control registers at 0x2254-0x226c and the material registers at 0x2210-0x2250. */
#ifndef OPTICS_R100_H
#define OPTICS_R100_H
#include <stdint.h>
struct OpticsR200;
typedef struct OpticsR100 OpticsR100;
/* The R200 translator that takes the vector state; not owned. */
OpticsR100 *optics_r100_create(struct OpticsR200 *);
void optics_r100_destroy(OpticsR100 *);
/* A 3D register write at 0x2000-0x4fff: the TCL vector and scalar ports (0x2200-0x220c) and the material registers
 * (0x2210-0x2250) reach the R200 translator under its indices; the rest is read from the register file at the draw. */
void optics_r100_write(OpticsR100 *, uint32_t address, uint32_t value);
/* Dwords of one vertex of this VC_FORMAT (the first word of a draw packet); 0: the format has what is not translated
 * (a second position or normal, blend weights, a fourth texture set, both a packed and a float colour). */
unsigned optics_r100_vertex_dwords(uint32_t format);
/* An immediate packet's vertices, in place, in the order of the R200's: the fog float (FPFOG, after the colours here)
 * moves before them. */
void optics_r100_vertices(uint32_t format, uint32_t *vertex, unsigned count);
/* The R100 register file as the R200's for a draw with this VC_FORMAT and VC_CNTL (the packet's first two words); NULL
 * with the reason when the state is outside what is rewritten. Valid until the next call. */
const uint32_t *optics_r100_image(OpticsR100 *, const uint32_t *reg, uint32_t format, uint32_t cntl,
                                  const char **reason);
#endif
