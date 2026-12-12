/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Test-only C structure accessors. Storage and lifetime belong to Python. */
#include "pt_vsa100.h"
size_t case_size(void) { return sizeof(PtVsa100); }
uint32_t case_clut(PtVsa100 *v,unsigned i) { return v->palette[i & 511]; }
uint64_t case_unknown(PtVsa100 *v,unsigned i) { return i < PT_VSA_REGIONS ? v->unknown[i] : 0; }
void case_mode(PtVsa100 *v,uint32_t *out) {
    PtVsaDisplay d;
    pt_vsa100_display(v,&d);
    out[0]=d.width; out[1]=d.height; out[2]=d.stride; out[3]=d.start; out[4]=d.format;
    out[5]=d.enabled; out[6]=d.cursor_start; out[7]=(uint32_t)d.cursor_x;
    out[8]=(uint32_t)d.cursor_y; out[9]=d.cursor_on; out[10]=d.clut_bank; out[11]=d.tiled;
    out[12]=d.cursor_color[0]; out[13]=d.cursor_color[1];
}

