/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_VOODOO1_H
#define PT_VOODOO1_H
/* The 3dfx Voodoo Graphics (SST-1) model: one FBI and one TREX, 2 MiB of frame buffer and 2 MiB of texture memory,
 * behind a 16 MiB BAR (src/voodoo1.c). */

#include <stddef.h>
#include <stdint.h>

enum {
    PT_V1_RAM = 2 * 1024 * 1024,
    PT_V1_BAR = 16 * 1024 * 1024
};
enum {
    PT_V1_UNMAPPED = 0,
    PT_V1_OK = 1,
    PT_V1_WAIT = -1,
    PT_V1_BAD_ACCESS = -2
};

/* Callers own both RAM banks and serialize device calls. Register arrays are
 * indexed by byte offset / 4; use the bus functions to access the device. */
typedef struct {
    uint8_t *fb, *texture;
    uint32_t fbi[256], trex[256], palette[256], clut[33];
    int64_t setup[2][32];
    uint32_t bar, init_enable, snoop[2], unsupported;
    unsigned command, irq_line, front, back;
    unsigned pci_head, pci_count, mem_head, mem_count, mem_page, mem_limit;
    struct {
        uint32_t address, data;
    } pci_fifo[64];
    unsigned pending, deferred, deferred_bank, retraces, blank, scanline, clock_stopped;
    uint64_t video_tick;
    uint32_t video_sync;
    unsigned video_phase, video_started;
    uint8_t pll[16][2], dac_palette[256][3], dac_rgb[3];
    uint8_t dac_mask, dac_cmd, dac_sample, dac_hidden;
    unsigned pll_index, pll_part, dac_index, dac_part, dac_read_mode;
} PtVoodoo1;

/* Reset controller state. The two disjoint RAM banks retain their contents. */
int pt_voodoo1_init(PtVoodoo1 *, uint8_t *frame, size_t frame_size, uint8_t *texture, size_t texture_size);
/* PCI little-endian numeric transfers; configuration space uses byte offsets.
 * MMIO address is the absolute 32-bit PCI bus address. WAIT means retry the
 * same transaction after service and/or a vertical retrace. */
int pt_voodoo1_config(PtVoodoo1 *, unsigned offset, unsigned size, int write, uint32_t *value);
int pt_voodoo1_mmio(PtVoodoo1 *, uint32_t address, unsigned size, int write, uint32_t *value);
/* Runs up to `budget` FIFO entries; returns how many ran. */
unsigned pt_voodoo1_service(PtVoodoo1 *, unsigned budget);
/* Advance scanout from monotonic machine time in nanoseconds. */
void pt_voodoo1_clock(PtVoodoo1 *, uint64_t now_ns);
/* Feed the inactive-sync counter and VSYNC level directly when driving a test clock. */
void pt_voodoo1_scan(PtVoodoo1 *, unsigned line, int vsync);
/* 1 while the monitor switch passes the host's video (so at reset), 0 while the card has the monitor.
 * Forward observed external bus cycles only if PCI snooping is enabled. */
int pt_voodoo1_vga_pass(const PtVoodoo1 *);
void pt_voodoo1_snoop(PtVoodoo1 *, uint32_t address, int io, int write);
/* The displayed pixel at x, y as 0x00RRGGBB, after the DAC's colour table; 0 outside the picture or with video off. */
uint32_t pt_voodoo1_scanout(const PtVoodoo1 *, unsigned x, unsigned y);
#endif
