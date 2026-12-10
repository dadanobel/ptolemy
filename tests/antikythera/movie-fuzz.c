/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A libFuzzer entry point with a deterministic two-format driver for Apple clang. */
#include "../../src/antikythera/qt_movie.h"
#include <assert.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n) {
    uint8_t *movie;
    size_t size;
    const char *err = pt_qt_movie(p, n, &movie, &size);
    assert(err ? !movie && !size : movie && size > 16);
    free(movie);
    return 0;
}
#ifdef PT_MEDIA_FUZZ_DRIVER
#include <stdio.h>
#include <string.h>
static uint32_t state = 2601207;
static uint32_t random_word(void) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}
int main(int argc, char **argv) {
    uint8_t seed[16384], data[sizeof seed];
    if (argc < 2)
        return 2;
    for (int f = 1; f < argc; ++f) {
        FILE *in = fopen(argv[f], "rb");
        if (!in)
            return 2;
        size_t n = fread(seed, 1, sizeof seed, in);
        int ok = n && feof(in);
        fclose(in);
        if (!ok)
            return 2;
        for (int i = 0; i < 10000; i++) {
            memcpy(data, seed, n);
            size_t len = i % 4 ? n : random_word() % n;
            unsigned flips = 1 + random_word() % 6;
            while (flips--)
                data[random_word() % n] ^= (uint8_t)(1 + random_word() % 255);
            LLVMFuzzerTestOneInput(data, len);
        }
        printf("%s: 10000 bounded mutation/truncation inputs passed\n", argv[f]);
    }
    return 0;
}
#endif
