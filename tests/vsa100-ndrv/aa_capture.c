/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "pt_vsa100.h"

/* Read-only snapshots, including the internal register responsible for a rejected FIFO command. */
void case_aa_state(const PtVsa100 *v, uint32_t *out) {
    unsigned regs[] = {0x1e0,0x210,0x1ec,0x1f0,0x1f4,0x1f8,0x110,0x250,0x254};
    for (unsigned i=0; i < sizeof regs / sizeof regs[0]; ++i)
        out[i] = v->r3[regs[i]/4];
    out[9] = v->raster.secondary[0];
    out[10] = v->raster.secondary[1];
    out[11] = v->io[0xe4/4];
    out[12] = v->io[0xfc/4];
    out[13] = v->io[0x5c/4];
    out[14] = v->io[0xe8/4];
    out[15] = v->raster.refused_reg;
    out[16] = v->raster.refused_value;
    out[17] = v->fifo[0].fault;
    out[18] = v->raster.swaps;
    out[19] = v->raster.pending;
    out[20] = v->pci[0x80/4];
    out[21] = v->pci[0x90/4];
    out[22] = v->pci[0x94/4];
    out[23] = v->raster.overlay[1];
}
