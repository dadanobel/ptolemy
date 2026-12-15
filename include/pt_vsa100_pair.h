/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_VSA100_PAIR_H
#define PT_VSA100_PAIR_H
/* A Voodoo 5: two VSA-100 chips as the two functions of one PCI slot (vsa100_pair.c). */
#include "pt_vsa100.h"

/* Attach after both chips were initialized. Each has its own 32 MiB of memory. */
typedef struct {
    PtVsa100 *chip[2];
    unsigned next;
    uint32_t shown[2][2]; /* each chip's desktop and overlay start in the last SLI picture (pt_vsa100_pair_rgba) */
    /* 1 (pt_vsa100_pair_attach): a counted command FIFO's granules are lent while the slave snoops
     * (PtVsa100.fifo_mirror); 0: its words trap, every one an exit. */
    unsigned mirror_fifos;
    /* The slave's lines as the master's video registers fetch them, when the slave's own video processor is off
     * (pair_video): a copy of the master with the slave's memory, made at each picture. */
    PtVsa100 *look;
    PtVsaLines *lines[2]; /* each chip's scan line of the SLI picture (pt_vsa100_line) */
    /* pt_vsa100_pair_freeze: the master, the slave and, for pair_video, the master with the slave's memory - copies of
     * the registers the picture reads (the memories are the chips'). */
    PtVsa100 *frozen;
    /* 1 (pt_vsa100_pair_attach): both chips run by one while their counted FIFO is one stream (pair_runs) - the
     * master's writes are the slave's too, its SLI batches draw both chips' rows (PtVsa100.exec_partner); exec:
     * now. */
    unsigned run_by_one, exec;
    unsigned older; /* pt_vsa100_pair_older: the registers swapped (bits 0, 1: desktop, overlay; 4: on) */
    /* 1: with BAR0 snooped (the slave's cfgInitEnable bits 12 and 30), every write of the master's BAR0 reaches the
     * slave - its command FIFO's registers, the 2D and 3D registers - not only the init registers. 3dfx's Mac OS 9
     * driver programs the slave's video alone and feeds it nothing else: the slave takes the master's command FIFO
     * set-up from BAR0 and its words from BAR1, and draws the same frames, which the master's video mixes in for 4x
     * FSAA (cfgVideoCtrl0 00002019). Left 0, the slave draws nothing and the picture averages the frame with whatever
     * its memory holds. No oracle yet says which writes the board snoops, so this is the engine's choice. */
    unsigned snoop_bar0;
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
/* The same, stopping as well once the commands run hold `words` words between the chips (*cut set then): a texture
 * download is one packet of up to 16386 words, and 1024 of them are no measure of the time the caller holds the model
 * for. */
unsigned pt_vsa100_pair_service_words(PtVsa100Pair *, unsigned budget, uint64_t words, int *cut);
/* Either chip's interrupt (one line for the slot). */
int pt_vsa100_pair_irq_line(const PtVsa100Pair *);
/* Two cards: whether this one's picture goes to the window (show: PT_SHOW - "v5", "radeon", else by vidProcCfg). */
int pt_vsa100_pair_shows(const PtVsa100Pair *, const char *show);
/* The board's picture as RGBA rows: the master's alone, or with SLI the scan lines of both chips as sliCtrl interleaves
 * them. 0 as pt_vsa100_rgba, or an SLI form not modelled - or, with SLI, while one chip has swapped and the other,
 * busy, has still to: the last picture stands (the frame of each chip's own, in bands, was the board's tearing). */
int pt_vsa100_pair_rgba(PtVsa100Pair *, uint8_t *dst, size_t bytes, size_t pitch);
/* pt_vsa100_pair_rgba in two steps: the registers it reads copied (with the model held; 0 where it would give no
 * picture before reading a pixel), then the picture from the copy, which needs only the chips' memories - the model
 * can be let go between, as converting an SLI frame with its overlay takes milliseconds. A copy's surfaces are the
 * ones shown when it was taken: what the chips draw into them after that may be in the picture. */
int pt_vsa100_pair_freeze(PtVsa100Pair *, size_t bytes, size_t pitch);
int pt_vsa100_pair_rgba_frozen(PtVsa100Pair *, uint8_t *dst, size_t bytes, size_t pitch);
/* pt_vsa100_shown_hash of what pt_vsa100_pair_rgba reads: the master's, with SLI the slave's and their
 * configuration too. */
uint64_t pt_vsa100_pair_shown_hash(PtVsa100Pair *);
/* pt_vsa100_touch_shown for what pt_vsa100_pair_rgba reads: the master's surfaces, with SLI the slave's copies of
 * the same bytes of its memory. */
void pt_vsa100_pair_touch_shown(PtVsa100Pair *);
/* 1: pt_vsa100_pair_touch_shown would wait for the GPU now - the picture can wait for the next retrace instead (the
 * batches that draw the shown surfaces are started on the way). */
int pt_vsa100_pair_shown_busy(PtVsa100Pair *);
/* on: the frame shown before the last swap in the video registers instead (each chip's desktop and overlay start the
 * swap replaced, raster.before) - 0 when no swap replaced them; off (0): the registers back. A picture of the frame
 * the GPU has finished while it still draws the one swapped in last. The caller turns it off before the lock goes. */
int pt_vsa100_pair_older(PtVsa100Pair *, int on);
/* How many of the master's batches started last may go on drawing while pt_vsa100_pair_touch_shown waits for none
 * (the SLI batches are the master's); UINT32_MAX: any. */
unsigned pt_vsa100_pair_shown_keep(PtVsa100Pair *);
#endif
