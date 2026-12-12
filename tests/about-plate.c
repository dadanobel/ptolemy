/* SPDX-License-Identifier: GPL-2.0-or-later
 * The plain C of the About window's puzzle (guest/agent/about.h): Mars by the Almagest and the plate of one bit.
 *   - the model against the book: the three oppositions of Mars that Ptolemy builds it on (X 7: the planet stood at
 *     Gemini 21;0, Leo 28;50 and Sagittarius 2;34, opposite the mean Sun) and his count of 37 returns of the
 *     retrogradation in 79 years (IX 3);
 *   - the plate: its sixteen pieces differ on every day tried, a shuffled board is the plate's pieces rearranged, the
 *     board put together is the plate itself.
 * With an argument, writes the plate and a shuffled board with numbers on today's date there as PBM pictures. */
#include "../guest/agent/about.h"
#include <assert.h>

static double julian(int year, int month, int day, double hour) { /* the Julian calendar, hours at Alexandria */
    return floor(365.25 * (year + 4716)) + floor(30.6001 * (month + 1)) + day - 1524.5 + (hour - 2) / 24;
}
static int piece_differs(const unsigned char *p, int a, int b) {
    int y, differ = 0;
    for (y = 0; y < PT_ABOUT_PIECE; y++)
        differ +=
                memcmp(p + (a / 4 * PT_ABOUT_PIECE + y) * PT_ABOUT_SIDE + a % 4 * PT_ABOUT_PIECE,
                       p + (b / 4 * PT_ABOUT_PIECE + y) * PT_ABOUT_SIDE + b % 4 * PT_ABOUT_PIECE, PT_ABOUT_PIECE) != 0;
    return differ;
}
static void pbm(const char *path, const unsigned char *p) {
    FILE *f = fopen(path, "w");
    int i;
    assert(f);
    fprintf(f, "P1\n%d %d\n", PT_ABOUT_SIDE, PT_ABOUT_SIDE);
    for (i = 0; i < PT_ABOUT_SIDE * PT_ABOUT_SIDE; i++)
        fprintf(f, "%d%c", p[i], i % PT_ABOUT_SIDE == PT_ABOUT_SIDE - 1 ? '\n' : ' ');
    fclose(f);
}

int main(int argc, char **argv) {
    static const struct {
        int year, month, day;
        double hour, longitude;
    } opposition[3] = {{130, 12, 15, 1, 81}, {135, 2, 21, 21, 148 + 50 / 60.0}, {139, 5, 27, 22, 242 + 34 / 60.0}};
    static unsigned char plate[PT_ABOUT_SIDE * PT_ABOUT_SIDE], pixels[PT_ABOUT_SIDE * PT_ABOUT_SIDE];
    int board[16] = {10, 2, 1, 6, 11, 7, 12, 0, 14, 3, 4, 5, 13, 8, 15, 9}, i, j, x, y, retrograde = 0, returns = 0;
    double today = (double)time(NULL) / 86400 + 2440587.5 - PT_ABOUT_EPOCH, before = pt_about_mars(0).longitude, d;
    char caption[80];

    for (i = 0; i < 3; i++) {
        int year = opposition[i].year - (opposition[i].month < 3),
            month = opposition[i].month + (opposition[i].month < 3 ? 12 : 0);
        PtAboutMars m = pt_about_mars(julian(year, month, opposition[i].day, opposition[i].hour) - PT_ABOUT_EPOCH);
        double sun = fmod(m.sun * 180 / 3.14159265358979323846 + 180, 360);
        assert(fabs(m.longitude - opposition[i].longitude) < 0.1 && fabs(m.longitude - sun) < 0.1);
        assert(fabs(hypot(m.gx - m.cx, m.gy - m.cy) - 60) < 1e-9 &&
               fabs(hypot(m.px - m.gx, m.py - m.gy) - 39.5) < 1e-9);
    }
    for (d = 1; d < 79 * 365.25; d++) {
        double now = pt_about_mars(d).longitude, step = now - before;
        step -= 360 * floor(step / 360 + 0.5);
        returns += step < 0 && !retrograde;
        retrograde = step < 0;
        before = now;
    }
    assert(returns == 37);
    pt_about_caption(caption, sizeof caption, julian(139, 5, 27, 22) - PT_ABOUT_EPOCH);
    assert(!strcmp(caption, "May 139: Mars in Sagittarius 2;31, retrograde"));
    pt_about_caption(caption, sizeof caption, 2461380.0 - PT_ABOUT_EPOCH); /* 5 December 2026, noon at Greenwich */
    assert(!strncmp(caption, "December 2026: Mars in ", 23));

    for (d = today - 40000; d < today + 40000; d += 97) {
        pt_about_scene(plate, d);
        for (i = 0; i < 16; i++)
            for (j = 0; j < i; j++)
                assert(piece_differs(plate, i, j) > 2);
    }
    pt_about_scene(plate, today);
    pt_about_board(pixels, plate, board, 0);
    for (i = 0; i < 16; i++)
        for (y = 1; y < PT_ABOUT_PIECE - 1; y++)
            for (x = 1; x < PT_ABOUT_PIECE - 1; x++) {
                int home = board[i] - 1,
                    got = pixels[(i / 4 * PT_ABOUT_PIECE + y) * PT_ABOUT_SIDE + i % 4 * PT_ABOUT_PIECE + x];
                assert(got == (home < 0 ? (x + y) & 1
                                        : plate[(home / 4 * PT_ABOUT_PIECE + y) * PT_ABOUT_SIDE +
                                                home % 4 * PT_ABOUT_PIECE + x]));
            }
    if (argc > 1) {
        char path[1024];
        snprintf(path, sizeof path, "%s/about-plate.pbm", argv[1]);
        pbm(path, plate);
        pt_about_board(pixels, plate, board, 1);
        snprintf(path, sizeof path, "%s/about-board.pbm", argv[1]);
        pbm(path, pixels);
    }
    for (i = 0; i < 16; i++)
        board[i] = (i + 1) % 16;
    assert(pt_about_solved(board));
    pt_about_board(pixels, plate, board, 1);
    assert(!memcmp(pixels, plate, sizeof plate));
    puts("about-plate: PASS");
    return 0;
}
