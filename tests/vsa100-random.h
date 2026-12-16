/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Random pipeline states and triangles for two cards that must stay equal (vsa100-pipe.c, vsa100-gpu.c). The test
 * supplies both(register, value): a 3D register write to both cards; issue(register, value, ok): a draw command to
 * each in its own way, ok[i] whether card i took it; y_origin(value): vidDesktopOverlay's origin field of both. */
static uint64_t seed = 0x9e3779b97f4a7c15u;
static unsigned rnd(void) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return (unsigned)(seed >> 16);
}
static unsigned pick(unsigned percent) {
    return rnd() % 100 < percent;
}
static uint32_t fbits(float f) {
    uint32_t n;
    memcpy(&n, &f, 4);
    return n;
}
static void state(void) {
    unsigned rm = rnd() % 3, wide = rm == 2;
    y_origin((180 + rnd() % 200) << 18);
    uint32_t render = rm | (pick(30) ? 4 | (180 + rnd() % 200) << 3 : 0) | (rnd() % 3) << 15 | (rnd() & 15) << 17 |
                      (pick(20) ? 1u << 21 : 0) | (pick(20) ? 1u << 25 : 0);
    both(RENDER, render);
    unsigned px = 256 * (wide ? 4 : 2);
    both(COLOR_BASE, 0);
    both(COLOR_STRIDE, pick(50) ? 0x8000 | px / 128 : px);
    both(AUX_BASE, AUX_AT);
    both(AUX_STRIDE, pick(50) ? 0x8000 | px / 128 : px);
    both(COLOR_BASE, 0x80000000u | SECOND);
    both(AUX_BASE, 0x80000000u | (SECOND + AUX_AT));
    unsigned x0 = pick(70) ? 0 : rnd() % 100, y0 = pick(70) ? 0 : rnd() % 100;
    both(CLIPX, x0 << 16 | (x0 + 1 + rnd() % 200));
    both(CLIPY, y0 << 16 | (y0 + 1 + rnd() % 200));
    both(CLIPX1, (pick(15) ? 0x80000000u : 0) | (rnd() % 60 * 2) << 16 | (60 + rnd() % 60) * 2);
    both(CLIPY1, (pick(50) ? 0x80000000u : 0) | (rnd() % 60) << 16 | (60 + rnd() % 60));
    uint32_t fbz = (pick(85) ? 1 : 0) | (pick(15) ? 2 : 0) | (pick(20) ? 4 : 0) | (!wide && pick(40) ? 8 : 0) |
                   (pick(50) ? 16 : 0) | (rnd() & 7) << 5 | (pick(50) ? 256 : 0) | (pick(90) ? 512 : 0) |
                   (pick(60) ? 1024 : 0) | (pick(30) ? 0x800 : 0) | (pick(60) ? 1u << 12 : 0) |
                   (pick(10) ? 1u << 13 : 0) | (pick(20) ? 1u << 16 : 0) | (pick(40) ? 1u << 17 : 0) |
                   (pick(20) ? 1u << 18 : 0) | (pick(10) ? 1u << 20 : 0) | (pick(20) ? 1u << 21 : 0);
    both(FBZ, fbz);
    both(PATH, (rnd() << 16 ^ rnd()) & ~(1u << 27));
    static const unsigned alpha24[] = {0, 1, 3, 4, 5, 7};
    unsigned sa = wide ? alpha24[rnd() % 6] : (rnd() & 1) * 4, da = wide ? alpha24[rnd() % 6] : (rnd() & 1) * 4;
    unsigned sf = pick(20) ? 15 : rnd() % 10, df = pick(20) ? 15 : rnd() % 10;
    both(ALPHA, (pick(25) ? 1 : 0) | (rnd() & 7) << 1 | (pick(40) ? 16 : 0) | sf << 8 | df << 12 | sa << 16 | da << 20 |
                        (rnd() & 255) << 24);
    both(FOG, (pick(30) ? 1 : 0) | (rnd() & 0x3fffe));
    both(STENCIL, (rnd() & 0xffffff) | (wide && pick(40) ? 1u << 24 : 0) | (rnd() & 7) << 25);
    both(ST_OP, rnd() & 0x777);
    uint32_t ex = rnd() << 16 ^ rnd();
    if (((ex >> 14) & 3) == 3)
        ex ^= 1u << 14;
    if (((ex >> 26) & 3) == 3)
        ex ^= 1u << 26;
    both(COMBINE, (ex & ~0xa0000000u) | (pick(30) ? 0x80000000u : 0));
    both(COLOR0, rnd() << 16 ^ rnd());
    both(COLOR1, rnd() << 16 ^ rnd());
    both(ZA, rnd() << 16 ^ rnd());
    both(KEY, rnd() << 16 ^ rnd());
    both(RANGE, rnd() << 16 ^ rnd());
    both(FOG_COLOR, rnd() << 16 ^ rnd());
    both(STIPPLE, rnd() << 16 ^ rnd());
    for (unsigned i = 0; i < 32; i++)
        both(FOG_TABLE + i, rnd() << 16 ^ rnd());
#ifdef RANDOM_SLI_AS_GLIDE /* vsa100-gpu.c: SLI as Glide sets it, a chip's rows its own lines (batches draw it) */
    if (pick(8)) {
        unsigned m = 1 + rnd() % 2, band = 1u << rnd() % 6;
        both(SLI, pick(60) ? 1u << 26 | m << 24 | (band - 1) << 16 | (rnd() % (1u << m)) * band << 8 |
                                 ((1u << m) - 1) * band
                           : 1u << 26 | (rnd() & 3) << 24 | (rnd() & 3) << 16 | (rnd() & 1) << 8 | 1);
    } else
        both(SLI, 0);
#else
    both(SLI, pick(5) ? 1u << 26 | (rnd() & 3) << 24 | (rnd() & 3) << 16 | (rnd() & 1) << 8 | 1 : 0);
#endif
    both(AA, pick(8) ? 1u << 28 | (pick(30) ? 1u << 30 : 0) | (rnd() & 0xfffffff) : 0);
}
static float span(float lo, float hi) {
    return lo + (hi - lo) * (float)(rnd() & 0xffffff) / 16777216.f;
}
static int last_x, last_y; /* a pixel near the last triangle */
/* A triangle through the vertex, start and gradient registers and triangleCMD. */
static void direct_triangle(int *ok) {
    int fp = pick(40), cx = (int)(rnd() % 220), cy = (int)(rnd() % 220), size = pick(80) ? 40 : 200;
    float c[6];
    last_x = cx;
    last_y = cy;
    for (unsigned i = 0; i < 6; i++) {
        c[i] = (float)(i & 1 ? cy : cx) + span((float)-size, (float)size);
        both((fp ? 0x22 : 2) + i, fp ? fbits(c[i]) : (uint32_t)(int)(c[i] * 16) & 0xffff);
    }
    /* the command's bit 31 is the sign of the area; a wrong one is refused */
    unsigned negative = (c[2] - c[0]) * (c[5] - c[1]) - (c[3] - c[1]) * (c[4] - c[0]) < 0;
    unsigned flat_w = pick(15) ? 1 + (rnd() & 1) : 0;
    for (unsigned group = 0; group < 3; group++)
        for (unsigned k = 0; k < 8; k++) {
            unsigned reg = (fp ? 0x28 : 8) + group * 8 + k;
            float v = k == 7   ? (group ? span(-.01f, .01f) : span(-.2f, 1.5f))
                      : k == 3 ? (group ? span(-900, 900) : span(-9000, 70000))
                      : k > 4  ? (group ? span(-4, 4) : span(-300, 300))
                               : (group ? span(-9, 9) : span(-60, 320));
            if (k == 7 && flat_w) /* a constant W of exactly 0 or 1, as a 2D overlay has */
                v = group ? 0 : (float)(flat_w - 1);
            if (pick(1))
                v *= 1e7f;
            unsigned frac = k == 7 ? 30 : k == 5 || k == 6 ? 18 : k == 3 && (card[0].r3[RENDER] & 3) == 2 ? 4 : 12;
            both(reg, fp ? fbits(v) : (uint32_t)(int64_t)ldexp(v, (int)frac));
        }
    issue(fp ? 0x40 : 0x20, (pick(95) ? negative : !negative) << 31, ok);
}
/* A strip or fan through the setup unit: sBeginTriCMD, then sDrawTriCMD per vertex. */
static void setup_vertex(int begin, int *ok) {
    static const unsigned param[] = {RED, GREEN, BLUE, ALPHA_V, Z_V, W_V, W0_V, S0_V, T0_V, W1_V, S1_V, T1_V};
    float x = span(-20, 240), y = span(-20, 240);
    last_x = (int)x;
    last_y = (int)y;
    both(VX, fbits(x));
    both(VY, fbits(y));
    for (unsigned i = 0; i < 12; i++) {
        float v = i < 4                        ? span(-30, 290)
                  : i == 4                     ? span(-100, 66000)
                  : i == 5 || i == 6 || i == 9 ? span(0, 1.2f)
                                               : span(-200, 200);
        both(param[i], pick(1) ? 0xf0f0f0f0u : fbits(v));
    }
    issue(begin ? BEGIN : DRAW, 0, ok);
}
