/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_QT_MOVIE_H
#define PT_QT_MOVIE_H
#include <stddef.h>
#include <stdint.h>

/* A clear, finite fMP4 (init + fragments) or single-program MPEG-2 TS clip.
 * On success returns NULL and a malloc'd progressive movie. On error returns an
 * English reason and leaves the output empty. No I/O or external references. */
const char *pt_qt_movie(const uint8_t *input, size_t length, uint8_t **movie, size_t *size);
/* HTTP single range for a finalized movie. Returns status 200, 206 or 416. */
int pt_qt_range(const char *header, size_t size, size_t *first, size_t *length);
#endif
