/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_GPU_MEMORY_H
#define PT_GPU_MEMORY_H
#include <stdint.h>

typedef struct {
    uint32_t vram, aperture, base;
} PtGpuMemory;
/* mac99's current 1 GiB PCI window also contains MacIO. A 1 GiB-aligned
 * framebuffer BAR cannot fit without overlapping it; 512 MiB VRAM needs a
 * different board map, not merely a larger allocation. Zero means 128 MiB. 64 MiB is Mac OS 9's (owner, 5.12): as a
 * Radeon 9000 Mac Edition, and the BAR (both apertures) stays inside one 256 MiB segment, the only part of a BAR Mac
 * OS 9 maps (u727: the 16-bit screen in aperture 1 at b0008000, unmapped with 256 MiB, killed the system). */
static inline int pt_gpu_memory(unsigned mib, PtGpuMemory *out) {
    if (!out || (mib && mib != 64 && mib != 128 && mib != 256))
        return 0;
    uint32_t bytes = (mib ? mib : 128u) << 20;
    *out = (PtGpuMemory){bytes, bytes * 2u, bytes <= (128u << 20) ? 0x90000000u : 0xa0000000u};
    return 1;
}
#endif
