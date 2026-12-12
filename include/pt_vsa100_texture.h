/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_VSA100_TEXTURE_H
#define PT_VSA100_TEXTURE_H
/* VSA-100 texture units: where the levels of each unit start and how its texels are fetched (vsa100_texture.c). */
#include "pt_vsa100_pipe.h"
#include <stdint.h>
/* Where the levels of a unit start (PtVsaTmuState.level), kept with the registers they came from
 * (vsa100_texture.c, pt_vsa100_texture_state). */
typedef struct {
    uint32_t key[6], level[12];
    unsigned valid;
} PtVsaLevelCache;
typedef struct {
    uint32_t mode, lod, detail, base[4], stride, init, combine, key, range;
    PtVsaTmuTable table;
    PtVsaLevelCache levels;
} PtVsaTmu;
typedef struct {
    PtVsaTmu unit[2];
} PtVsa100Texture;
#endif
