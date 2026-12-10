/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_ANTIKYTHERA_FONT_H
#define PT_ANTIKYTHERA_FONT_H
#include <stddef.h>
#include <stdint.h>
/* A static TrueType subset of a WOFF, WOFF2 or sfnt. Free the returned buffer. */
uint8_t *pt_web_font_subset(const uint8_t *input, size_t length, const uint16_t *chars, size_t count, size_t *size);
#endif
