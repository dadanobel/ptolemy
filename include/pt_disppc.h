/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_DISPPC_H
#define PT_DISPPC_H
#include <stddef.h>
#include <stdint.h>
/* One 32-bit PowerPC instruction as text, in the syntax GNU as takes back (register names r, f, v, cr; branch targets
 * as absolute addresses). For the engine's own reports of what a guest was executing. A word that is no instruction
 * the table knows comes out as ".long 0x...". Returns 1 for a known instruction, 0 for .long. */
int pt_disppc(uint32_t word, uint32_t address, char *text, size_t size);
#endif
