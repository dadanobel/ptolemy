/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_VSA100_PAIR_H
#define PT_VSA100_PAIR_H
/* A Voodoo 5: two VSA-100 chips as the two functions of one PCI slot (vsa100_pair.c). */
#include "pt_vsa100.h"

/* Attach after both chips were initialized. Each has its own 32 MiB of memory. */
typedef struct {
    PtVsa100 *chip[2];
    unsigned next;
} PtVsa100Pair;
/* Joins two initialized chips as functions 0 (master, the monitor) and 1 (slave): their straps, chip IDs and the
 * slave's class as one board sets them. 0: chips missing, or memories that overlap. */
int pt_vsa100_pair_attach(PtVsa100Pair *, PtVsa100 *master, PtVsa100 *slave);
/* PCI configuration space of function 0 or 1; the slave without a ROM has no expansion ROM BAR. */
int pt_vsa100_pair_config(PtVsa100Pair *, unsigned function, unsigned offset, unsigned size, int write,
                          uint32_t *value);
int pt_vsa100_pair_view_fault(PtVsa100Pair *, uint32_t offset, int write);
/* An access to a BAR of function 0 or 1. With SLI snooping on, the master's frame buffer writes (and the init
 * registers' writes it enables) reach the slave as well, and its reads come from the chip that owns the line. A cmdBump
 * write runs the FIFOs at once. */
int pt_vsa100_pair_mmio(PtVsa100Pair *, unsigned function, unsigned bar, uint32_t offset, unsigned size,
                        int write, uint32_t *value);
/* Both chips' display time. */
void pt_vsa100_pair_clock(PtVsa100Pair *, uint64_t ns);
/* Up to `budget` commands, one chip after the other; returns how many ran. */
unsigned pt_vsa100_pair_service(PtVsa100Pair *, unsigned budget);
/* Either chip's interrupt (one line for the slot). */
int pt_vsa100_pair_irq_line(const PtVsa100Pair *);
/* Two cards: whether this one's picture goes to the window (show: PT_SHOW - "v5", "radeon", else by vidProcCfg). */
int pt_vsa100_pair_shows(const PtVsa100Pair *, const char *show);
/* The board's picture as RGBA rows: the master's alone, or with SLI the scan lines of both chips as sliCtrl interleaves
 * them. 0 as pt_vsa100_rgba, or an SLI form not modelled. */
int pt_vsa100_pair_rgba(const PtVsa100Pair *, uint8_t *dst, size_t bytes, size_t pitch);
#endif
