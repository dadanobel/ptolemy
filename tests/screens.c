/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The pointer over several screens against a model of IOHIDSystem (10.4 and 10.4.11/10.5) and four arrangements. */
#include "screens.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static struct { int x, y, w, h; } S[3];
static unsigned N; static int relative, whole, cx, cy, pin, hidden, buttons, rawx, rawy, fresh, clicks[3], clickx, clicky;
void pt_hid_pointer(PtHid *h, uint8_t b, int32_t x, int32_t y, int32_t w) { (void)h; (void)w; rawx = x; rawy = y; if (b & 1 && !(buttons & 1)) fresh |= 2; buttons = b; fresh |= 1; }
static int in(int k, int x, int y) { return x >= S[k].x && x < S[k].x + S[k].w && y >= S[k].y && y < S[k].y + S[k].h; }
static void guest(void) { /* one poll */
    if (!fresh) return;
    double lo = PT_WIDE_MIN, r = PT_WIDE_MAX - PT_WIDE_MIN; if (!whole) lo += r * .075, r *= .85;
    int x = (int)((rawx - lo) / r * S[pin].w) + (relative ? S[pin].x : 0), y = (int)((rawy - lo) / r * S[pin].h) + (relative ? S[pin].y : 0);
    if (rawx < lo && !relative) x--;
    int at = -1; for (unsigned k = 0; k < N; k++) if (in((int)k, x, y)) at = (int)k;
    if (at < 0) { x = x < S[pin].x ? S[pin].x : x > S[pin].x + S[pin].w - 1 ? S[pin].x + S[pin].w - 1 : x; y = y < S[pin].y ? S[pin].y : y > S[pin].y + S[pin].h - 1 ? S[pin].y + S[pin].h - 1 : y; at = pin; }
    pin = at; cx = x; cy = y; if (fresh & 2) { clicks[pin]++; clickx = cx - S[pin].x; clicky = cy - S[pin].y; } fresh = 0;
}
static int cursor(void *o, unsigned n, int *x, int *y, int *w, int *h) { (void)o; *w = S[n].w; *h = S[n].h; *x = cx - 4 - S[n].x; *y = cy - 4 - S[n].y; return !hidden && pin == (int)n; }
static PtHid tablet; static uint64_t now = 1000000000;
static void run(PtScreenPointer *p, int ms) { for (int i = 0; i < ms; i++) { now += 1000000; if (i % 8 == 7) guest(); pt_screens_service(p, &tablet, now); } }
static void go(PtScreenPointer *p, unsigned n, int fx, int fy, unsigned b) { PtInputEvent e = {.type = PT_INPUT_ABSOLUTE, .x = fx, .y = fy, .buttons = b, .screen = n}; pt_screens_take(p, &tablet, &e, now); }
static void check(PtScreenPointer *p, unsigned n, int fx, int fy) {
    go(p, n, fx, fy, 0); run(p, 120);
    int x = S[n].x + (int)((int64_t)fx * S[n].w / 32768), y = S[n].y + (int)((int64_t)fy * S[n].h / 32768);
    if (pin != (int)n || abs(cx - x) > 6 || abs(cy - y) > 6) { fprintf(stderr, "screen %u want %d,%d got %d: %d,%d\n", n + 1, x, y, pin + 1, cx, cy); abort(); }
}
int main(void) {
    static const int A[][3][4] = {
        {{0, 0, 1280, 800}, {1280, 0, 1024, 768}, {0}}, {{0, 0, 1280, 800}, {-1024, 32, 1024, 768}, {0}},
        {{0, 0, 2560, 1291}, {300, 1291, 1024, 768}, {0}}, {{0, 0, 1024, 768}, {-400, -1200, 1920, 1200}, {0}},
        {{0, 0, 1280, 800}, {2304, 0, 1024, 768}, {1280, 0, 1024, 768}}, {{0, 0, 1280, 800}, {-1024, 0, 1024, 768}, {1280, 200, 1920, 1080}}};
    for (int k = 0; k < 4; k++) for (unsigned a = 0; a < sizeof A / sizeof *A; a++) {
        relative = k & 1; whole = k >> 1; N = 0;
        for (int i = 0; i < 3 && A[a][i][2]; i++, N++) S[i].x = A[a][i][0], S[i].y = A[a][i][1], S[i].w = A[a][i][2], S[i].h = A[a][i][3];
        for (int start = 0; start < (relative ? 1 : (int)N); start++) {
        PtScreenPointer p; pt_screens_init(&p, N); p.cursor = cursor; pin = start; cx = S[pin].x + 12; cy = S[pin].y + 12; hidden = 0; buttons = 0;
        go(&p, 0, 16000, 16000, 0); run(&p, 3500); assert(p.learned && p.whole == whole);
        for (unsigned n = 0; n < N; n++) assert(p.screen[n].known && p.screen[n].x == S[n].x && p.screen[n].y == S[n].y);
        for (int r = 0; r < 60; r++) check(&p, (unsigned)rand() % N, rand() % 32768, rand() % 32768);
        for (unsigned n = 0; n < N; n++) { check(&p, n, 0, 0); check(&p, n, 32767, 32767); check(&p, n, 0, 32767); }
        check(&p, 0, 5000, 5000); int before = clicks[1]; /* a quick click right after entering the other window lands there */
        go(&p, 1, 20000, 20000, 0); now += 2000000; go(&p, 1, 20000, 20000, 1); now += 2000000; go(&p, 1, 20000, 20000, 0); run(&p, 100);
        assert(clicks[1] == before + 1 && abs(clickx - 20000 * S[1].w / 32768) < 7 && !buttons);
        S[1].x = 0; S[1].y = S[0].h; if (N == 2) { /* rearranged while it runs */
            for (int r = 0; r < 6; r++) { go(&p, r & 1, 9000 + 900 * r, 9000, 0); run(&p, 1500); } go(&p, 1, 12000, 9000, 0); run(&p, 1500); check(&p, 1, 12000, 9000); check(&p, 0, 12000, 9000); }
        S[1].x = A[a][1][0]; S[1].y = A[a][1][1];
        }
    }
    puts("PASS screens");
    return 0;
}
