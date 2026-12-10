/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Test driver: raw input font, UTF-16BE sorted codepoints, output subset. */
#include "../../src/antikythera/font.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    if (argc != 4)
        return 2;
    FILE *in = fopen(argv[1], "rb"), *u = fopen(argv[2], "rb");
    if (!in || !u)
        return 2;
    if (fseek(in, 0, SEEK_END))
        return 2;
    long n = ftell(in);
    if (n < 1 || n > (2 << 20) || fseek(in, 0, SEEK_SET))
        return 2;
    uint8_t *src = malloc(n);
    if (!src || fread(src, 1, n, in) != (size_t)n)
        return 2;
    uint16_t chars[256];
    unsigned nc = 0;
    int a, b;
    while ((a = fgetc(u)) != EOF) {
        if ((b = fgetc(u)) == EOF || nc >= 256)
            return 2;
        chars[nc++] = a * 256 + b;
    }
    fclose(u);
    fclose(in);
    size_t size;
    uint8_t *out = pt_web_font_subset(src, n, chars, nc, &size);
    free(src);
    if (!out)
        return 1;
    FILE *f = fopen(argv[3], "wb");
    if (!f || fwrite(out, 1, size, f) != size || fclose(f))
        return 2;
    free(out);
    return 0;
}
