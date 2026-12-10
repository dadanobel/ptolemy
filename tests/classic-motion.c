/* SPDX-License-Identifier: GPL-2.0-or-later */
/* 60-Hz host motion; the device owner, USB polling and the publication of Mouse have separate clocks. */
#include "devices.h"
#include "pointer_math.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    W = 1024,
    H = 768,
    N = 384
};
typedef struct {
    int x, y;
} Point;
typedef struct {
    unsigned due;
    Point pos;
} Sample;
typedef struct {
    int moving, still, backwards, edge_lag, settle, peak, end;
    double mean, p95, velocity_rms;
    int max_step;
} Metrics;
static uint32_t classic_low(void *arg) {
    (void)arg;
    return 0;
}
static int distance(Point a, Point b) {
    int x = abs(a.x - b.x), y = abs(a.y - b.y);
    return x > y ? x : y;
}
static int compare(const void *a, const void *b) {
    return *(const int *)a - *(const int *)b;
}
static Point target(int frame) {
    if (frame < 60)
        return (Point){220 + 3 * frame, 240 + frame};
    if (frame < 120)
        return (Point){400 - 3 * (frame - 60), 300 + frame - 60};
    if (frame < 180)
        return (Point){220, 360};
    if (frame < 240)
        return (Point){220 + (frame - 180), 360 - (frame - 180) / 2};
    if (frame < 300)
        return (Point){280 + 2 * (frame - 240), 330};
    if (frame < 360)
        return (Point){400, 330 - 2 * (frame - 300)};
    return (Point){400, 210};
}
static Metrics run(unsigned poll_ms, unsigned feedback_ms, unsigned curve, int capture, int trace) {
    PtDevices *d = calloc(1, sizeof *d);
    uint8_t ram[65536] = {0}, *low = ram + 0x800;
    PtBus bus = {0};
    PtPic pic;
    PtEvent event;
    _Atomic uint32_t kick = 0;
    pt_pic_init(&pic);
    pt_event_init(&event);
    assert(d && !pt_devices_init(d, (PtRam){ram, sizeof ram, NULL}, &bus, &pic, &event, &kick, NULL, 0, 0, 0));
    d->classic_low = classic_low;
    d->hid[1].configuration = 1;
    pt_write_be(low + 0x38, 2, H);
    pt_write_be(low + 0x3a, 2, W);
    low[0xcf] = 0xff;
    Point aim = target(0), visible = aim, prev = aim, step = {0, 0};
    double real_x = aim.x, real_y = aim.y;
    pt_write_be(low + 0x30, 4, (uint32_t)aim.y << 16 | (unsigned)aim.x);
    Sample queued[32];
    unsigned head = 0, tail = 0;
    int errors[N], reversal = -1, settle = -1, settling = 0;
    Metrics m = {0};
    for (unsigned t = 0; t < N * 100; t++) { /* one tick is 1/6000 s */
        if (!(t % 100)) {
            int f = (int)t / 100;
            Point new = target(f);
            step = (Point){new.x - aim.x, new.y - aim.y};
            aim = new;
            if (step.x || step.y) {
                PtInputEvent e = {.type = capture ? PT_INPUT_RELATIVE : PT_INPUT_ABSOLUTE};
                if (capture) {
                    e.x = step.x;
                    e.y = step.y;
                } else {
                    e.x = (int)(32767.0 * aim.x / W);
                    e.y = (int)(32767.0 * aim.y / H);
                    e.classic_axis_x = 1 + pt_pointer_axis((double)aim.x / W, W);
                    e.classic_axis_y = 1 + pt_pointer_axis((double)aim.y / H, H);
                }
                pt_input_send(&d->input, &e);
            }
            if (f == 61)
                reversal = f;
            if (f == 120 || f == 360) {
                settling = 1;
                settle = f;
            }
            if (f == 180)
                settling = 0;
        }
        while (head != tail && queued[head % 32].due <= t) {
            visible = queued[head++ % 32].pos;
            pt_write_be(low + 0x30, 4, (uint32_t)visible.y << 16 | (unsigned)visible.x);
        }
        if (!(t % 6) || !(t % 100))
            pt_devices_service(d, 1000000000ull + (uint64_t)t * 1000000000 / 6000);
        if (!(t % (poll_ms * 6))) {
            uint8_t b[8];
            int n = pt_hid_packet(&d->hid[1], 1, PT_USB_IN, b, sizeof b, t / 6);
            if (n != PT_USB_NAK) {
                assert(n >= 3);
                int dx = (int8_t)b[1], dy = (int8_t)b[2];
                int mag = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
                /* Independent curves: unit gain; fractional slow motion plus acceleration; fast acceleration. */
                double gain = curve == 0   ? 1.0
                              : curve == 1 ? (mag <= 4    ? 0.375
                                              : mag <= 12 ? 0.75
                                                          : 1.625)
                                           : (mag <= 4    ? 1
                                              : mag <= 12 ? 2
                                                          : 3);
                real_x += dx * gain;
                real_y += dy * gain;
                assert(tail - head < 32);
                queued[tail++ % 32] = (Sample){t + 6 * feedback_ms, {(int)lround(real_x), (int)lround(real_y)}};
            }
        }
        if (t % 100 == 99) {
            int f = (int)t / 100;
            if (step.x || step.y) {
                int err = distance(aim, visible), dx = visible.x - prev.x, dy = visible.y - prev.y;
                errors[m.moving++] = err;
                m.mean += err;
                if (err > m.peak)
                    m.peak = err;
                int vx = dx - step.x, vy = dy - step.y;
                m.velocity_rms += vx * vx + vy * vy;
                int span = distance(visible, prev);
                if (span > m.max_step)
                    m.max_step = span;
                m.still += !dx && !dy;
                m.backwards += dx * step.x + dy * step.y < 0;
                if (reversal >= 0 && dx < 0) {
                    m.edge_lag = f - reversal + 1;
                    reversal = -1;
                }
            }
            if (settling && distance(aim, visible)) {
                int frames = f - settle + 1;
                if (frames > m.settle)
                    m.settle = frames;
            }
            if (trace)
                printf("%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", f, aim.x, aim.y, visible.x, visible.y, step.x, step.y,
                       visible.x - prev.x, visible.y - prev.y);
            prev = visible;
        }
    }
    m.end = distance(visible, target(N - 1));
    m.mean /= m.moving;
    qsort(errors, m.moving, sizeof *errors, compare);
    m.p95 = errors[(m.moving * 95 + 99) / 100 - 1];
    m.velocity_rms = sqrt(m.velocity_rms / m.moving);
    assert(!pt_devices_close(d));
    free(d);
    pt_event_destroy(&event);
    pt_pic_destroy(&pic);
    return m;
}
int main(int argc, char **argv) {
    int measure = argc == 2 && !strcmp(argv[1], "--measure");
    if (argc == 2 && !strcmp(argv[1], "--trace")) {
        puts("frame\ttarget_x\ttarget_y\tMouse_x\tMouse_y\ttarget_dx\ttarget_dy\tMouse_dx\tMouse_dy");
        run(24, 4, 1, 0, 1);
        return 0;
    }
    if (argc != 1 && !measure)
        return 2;
    puts("route\tpoll_ms\tfeedback_ms\tcurve\tmoving\tmean_px\tp95_px\tmax_px\tstill\tbackwards\treversal_frames\tsettle_frames\tfinal_px\trms_delta_error_px\tmax_step_px");
    for (int mode = 0; mode < 2; mode++)
        for (unsigned p = 8; p <= 24; p += 8)
            for (unsigned delay = 4; delay <= 12; delay += 8)
                for (unsigned curve = 0; curve < 3; curve++) {
                    Metrics m = run(p, delay, curve, mode, 0);
                    if (!measure) {
                        assert(m.end == 0);
                        if (p == 24 && delay == 4 && curve == 0)
                            assert(m.p95 <= 6 && m.backwards == 0 && m.edge_lag <= 3);
                        if (p == 24 && delay == 4 && curve == 1)
                            assert(m.max_step <= 10 && m.velocity_rms < 2.5);
                    }
                    printf("%s\t%u\t%u\t%u\t%d\t%.3f\t%.0f\t%d\t%d\t%d\t%d\t%d\t%d\t%.3f\t%d\n", mode ? "rel" : "abs",
                           p, delay, curve, m.moving, m.mean, m.p95, m.peak, m.still, m.backwards, m.edge_lag, m.settle,
                           m.end, m.velocity_rms, m.max_step);
                }
    return 0;
}
