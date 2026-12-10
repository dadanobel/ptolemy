/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_VSA100_2D_H
#define PT_VSA100_2D_H
/* State of the VSA-100 2D engine between register writes (vsa100_2d.c): the host blit in progress, waits for vertical
 * blank, the modes seen. */
#include <stdint.h>
typedef struct {
    unsigned row, used, skip, first_bit, active, wait_vblank;
    uint64_t wait_retrace;
    unsigned dram_from_port;
    uint32_t edge_top[2];
    unsigned trace, modes;
    uint32_t seen[96][4];
    uint8_t host_row[8192 * 4 + 4];
} PtVsa1002D;
#endif
