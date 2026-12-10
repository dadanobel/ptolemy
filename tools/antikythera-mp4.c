/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Local finite-clip entry point. The destination must not already exist. */
#include "../src/antikythera/qt_movie.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: antikythera-mp4 INPUT NEW.mp4\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    long n = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (n < 1 || n > (64L << 20) || fseek(f, 0, SEEK_SET)) {
        fprintf(stderr, "input must be a seekable clip within 64 MiB\n");
        fclose(f);
        return 1;
    }
    uint8_t *input = malloc((size_t)n), *output = NULL;
    size_t size = 0;
    const char *error = "input read failed";
    if (input && fread(input, 1, (size_t)n, f) == (size_t)n)
        error = pt_qt_movie(input, (size_t)n, &output, &size);
    fclose(f);
    free(input);
    if (error) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    f = fopen(argv[2], "wbx");
    if (!f) {
        perror(argv[2]);
        free(output);
        return 1;
    }
    int failed = fwrite(output, 1, size, f) != size;
    free(output);
    if (fclose(f) || failed) {
        perror(argv[2]);
        remove(argv[2]);
        return 1;
    }
    return 0;
}
