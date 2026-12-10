/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_DIS68K_H
#define PT_DIS68K_H
#include <stddef.h>
#include <stdint.h>

/* Decode one 68020/030 integer instruction. Return 0 for missing bytes,
 * or 2 and dc.w for an unknown word. A zero-size output buffer is allowed. */
unsigned pt_dis68k(const uint8_t *code, size_t avail, uint32_t address, char *text, size_t size);
#endif
