/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Fast VRAM: the CPU-owner route for HVF stage-2 faults on the CPU view of the framebuffer aperture. The board calls it
 * from epicycle/hvf.c vm_enter before the device route, with the vCPU stopped in place. The frontend exports GPU results,
 * converts the faulting 16 KiB granule to the CPU's byte order and opens it (read-only for a read); the access then
 * re-runs natively. */
#include "frontend.h"
#include "cpu_access.h"

/* Stage-2 fault on guarded VRAM: decodes the access and asks the frontend to grant CPU ownership of the page. A grant
 * that had nothing to open did not clear the fault (the access is not the one decoded, or the mapping is not the
 * view's): the same one 64 times over is a bug and stops the engine. A granule the device took back in between is not
 * that - every display period takes the screen's granules back, and a guest may read one pixel from one place for as
 * long as it likes. */
static int fault(void *device, uint64_t offset, uint64_t far, int write, uint64_t pc, uint32_t in) {
    (void)far;
    OpticsA64Memory m;
    if (in && optics_a64_memory_decode(in, &m))
        write = !m.load; /* else the syndrome's WnR */
    static uint64_t last_pc, last_offset;
    static unsigned repeat;
    int r = optics_frontend_cpu_grant(device, offset, write);
    if (r != 2)
        repeat = 0;
    else if (repeat && pc == last_pc && offset == last_offset) {
        if (++repeat > 64)
            return -1;
    } else {
        last_pc = pc;
        last_offset = offset;
        repeat = 1;
    }
    return r < 0 ? -1 : 1;
}
__attribute__((constructor)) static void install(void) {
    optics_frontend_set_cpu_fault(fault);
}
