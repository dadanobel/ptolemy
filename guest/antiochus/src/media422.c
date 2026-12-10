/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "bench.h"

/* Keep the byte oracle in the G3 translation unit so both sides cannot share a VMX shuffle. */
int ant_media422(void) {
    static const unsigned widths[] = {2, 8, 14, 16, 18, 30, 32, 34};
    unsigned char y[64] __attribute__((aligned(16)));
    unsigned char u[64] __attribute__((aligned(16)));
    unsigned char v[64] __attribute__((aligned(16)));
    unsigned char out[128] __attribute__((aligned(16))), expected[sizeof out];
    uint32_t hash = 2166136261u;
    unsigned rows = 0, payload = 0, i, w, src, dst, uyvy;
    for (i = 0; i < sizeof y; ++i) {
        y[i] = (unsigned char)(13*i + 19);
        u[i] = (unsigned char)(29*i + 73);
        v[i] = (unsigned char)(47*i + 151);
    }
    for (w = 0; w < sizeof widths / sizeof widths[0]; ++w)
        for (src = 0; src < 16; ++src)
            for (dst = 0; dst < 16; ++dst)
                for (uyvy = 0; uyvy < 2; ++uyvy) {
                    unsigned width = widths[w], cu = (5*src + 3) & 15, cv = (7*src + 9) & 15;
                    unsigned start = 16 + dst;
                    unsigned char *row = expected + start;
                    /* Every row has guard bytes on both sides; change their pattern with the layout. */
                    for (i = 0; i < sizeof out; ++i)
                        out[i] = expected[i] = (unsigned char)(i + 31*dst + 67*uyvy);
                    for (i = 0; i < width; i += 2) {
                        row[2*i + uyvy] = y[src+i];
                        row[2*i + 2 + uyvy] = y[src+i+1];
                        row[2*i + 1 - uyvy] = u[cu+i/2];
                        row[2*i + 3 - uyvy] = v[cv+i/2];
                    }
                    ant_vmx_pack422(y+src, u+cu, v+cv, out+start, width, uyvy);
                    for (i = 0; i < sizeof out; ++i) {
                        if (out[i] != expected[i]) {
                            ant_text("format", uyvy ? "UYVY" : "YUYV");
                            ant_number("width", width);
                            ant_number("y_mod16", src);
                            ant_number("u_mod16", cu);
                            ant_number("v_mod16", cv);
                            ant_number("dst_mod16", dst);
                            ant_text("region", i < start || i >= start + 2*width ? "guard" : "payload");
                            ant_number("byte_from_row_start", (int)i - (int)start);
                            ant_number("expected_byte", expected[i]);
                            ant_number("actual_byte", out[i]);
                            return 0;
                        }
                    }
                    for (i = 0; i < 2*width; ++i)
                        hash = (hash ^ out[start+i]) * 16777619u;
                    rows++;
                    payload += 2*width;
                }
    ant_number("rows_checked", rows);
    ant_number("payload_bytes", payload);
    ant_number("guard_bytes", rows * sizeof out - payload);
    ant_number("payload_fnv1a32", hash);
    /* A second, offline reference pins the complete fixture even if both guest paths drift. */
    if (hash != 0x7c7d1b05u) {
        ant_number("expected_fnv1a32", 0x7c7d1b05u);
        return 0;
    }
    return 1;
}
