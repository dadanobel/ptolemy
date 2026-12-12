/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../../src/antikythera/qt_movie.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    size_t start, n;
    assert(pt_qt_range(NULL, 17, &start, &n) == 200 && !start && n == 17);
    assert(pt_qt_range("bytes=0-0", 17, &start, &n) == 206 && !start && n == 1);
    assert(pt_qt_range("bytes=9-", 17, &start, &n) == 206 && start == 9 && n == 8);
    assert(pt_qt_range("bytes=2-900", 17, &start, &n) == 206 && start == 2 && n == 15);
    assert(pt_qt_range("bytes=-4", 17, &start, &n) == 206 && start == 13 && n == 4);
    assert(pt_qt_range("bytes=-999999999999999999999", 17, &start, &n) == 206 && !start && n == 17);
    const char *bad[] = {"bytes=", "bytes=-0", "bytes=17-", "bytes=5-4", "bytes=0-1,3-5", "bytes=1-3x"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        assert(pt_qt_range(bad[i], 17, &start, &n) == 416);
    assert(pt_qt_range("items=1-2", 17, &start, &n) == 200);
    puts("PASS: complete movie, closed/open/suffix HTTP byte ranges and unsatisfiable requests");
}
