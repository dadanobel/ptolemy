/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "devices.h"
#include "pointer_math.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static PtDevices *dev;
static uint8_t ram[65536], *low = ram + 0x800;
static unsigned width, height, buttons, edges, hits[16][3], divisor = 1;
static uint64_t now;
static int x, y, frozen;

static uint32_t low_page(void *opaque) { (void)opaque; return 0; }
static void geometry(unsigned w, unsigned h) {
    width = w;
    height = h;
    pt_write_be(low + 0x38, 2, h);
    pt_write_be(low + 0x3a, 2, w);
    low[0xcf] = 0xff;
}
static void mouse(int xx, int yy) {
    x = xx; y = yy;
    pt_write_be(low + 0x30, 4, (uint32_t)y << 16 | (uint16_t)x);
}
static void send(unsigned type, int xx, int yy, unsigned b) {
    PtInputEvent e = {.type = type, .x = xx, .y = yy, .buttons = b};
    if (type == PT_INPUT_ABSOLUTE) {
        double fx = (double)xx / width, fy = (double)yy / height;
        e.x = fx * 32767; e.y = fy * 32767; /* also available to the generic USB tablet */
        e.classic_axis_x = 1 + pt_pointer_axis(fx, width);
        e.classic_axis_y = 1 + pt_pointer_axis(fy, height);
    }
    pt_input_send(&dev->input, &e);
}
static void ticks(unsigned n) {
    for (unsigned k = 0; k < n; k++) {
        now += 8000000;
        pt_devices_service(dev, now);
        if (now / 8000000 % 3) continue; /* delayed HID consumer */
        uint8_t report[8];
        int r = pt_hid_packet(&dev->hid[1], 1, PT_USB_IN, report, sizeof report, (uint16_t)(now / 1000000));
        if (r == PT_USB_NAK) continue;
        assert(r >= 3);
        if (buttons != report[0]) {
            buttons = report[0];
            assert(edges < 16);
            hits[edges][0] = buttons; hits[edges][1] = x; hits[edges++][2] = y;
        }
        if (!frozen) {
            int nx = x + (int8_t)report[1] / (int)divisor, ny = y + (int8_t)report[2] / (int)divisor;
            mouse(nx < 0 ? 0 : nx >= (int)width ? (int)width - 1 : nx,
                  ny < 0 ? 0 : ny >= (int)height ? (int)height - 1 : ny);
        }
    }
}
static void edge(unsigned n, unsigned b, unsigned xx, unsigned yy) {
    assert(n < edges && hits[n][0] == b && hits[n][1] == xx && hits[n][2] == yy);
}
static void geometry_test(unsigned w, unsigned h, int ox, int oy, int zoom) {
    for (unsigned dim = 0; dim < 2; dim++) {
        unsigned size = dim ? h : w;
        int offset = dim ? oy : ox;
        for (unsigned i = 0; i < size; i++) {
            double point = (offset + i * zoom) / 2.0; /* u591's Retina drawable to AppKit points */
            double f = (point - offset / 2.0) / (size * zoom / 2.0);
            assert((unsigned)pt_pointer_axis(f, size) * size / 32768 == i);
        }
    }
}
static void retarget_test(void) {
    PtHid h;
    uint8_t b[8];
    pt_hid_init(&h, PT_HID_MOUSE);
    h.configuration = 1;
    pt_hid_pointer(&h, 0, 7, -5, 0);
    pt_hid_scroll(&h, 3, 2);
    assert(!pt_hid_retarget(&h, 1, 7, -5, -2, 4)); /* different buttons */
    assert(!pt_hid_retarget(&h, 0, 6, -5, -2, 4)); /* different motion */
    assert(pt_hid_retarget(&h, 0, 7, -5, -2, 4));
    assert(pt_hid_packet(&h, 1, PT_USB_IN, b, sizeof b, 1) == 5);
    assert(b[0] == 0 && (int8_t)b[1] == -2 && b[2] == 4 && b[3] == 3 && b[4] == 2);
    assert(!pt_hid_retarget(&h, 0, -2, 4, 1, 1)); /* already delivered */
    pt_hid_pointer(&h, 0, 2, 1, 0);
    pt_hid_pointer(&h, 1, 0, 0, 0);
    assert(!pt_hid_retarget(&h, 0, 2, 1, 5, 2)); /* button edge in the queue */
    pt_hid_destroy(&h);
}
int main(void) {
    retarget_test();
    geometry_test(640, 480, 64, 48, 3);
    geometry_test(1024, 768, 0, 0, 2);
    PtBus bus = {0};
    PtPic pic;
    PtEvent event;
    _Atomic uint32_t kick = 0;
    pt_pic_init(&pic);
    pt_event_init(&event);
    dev = calloc(1, sizeof *dev);
    assert(dev && !pt_devices_init(dev, (PtRam){ram, sizeof ram, NULL}, &bus, &pic, &event, &kick, NULL, 0, 0, 0));
    dev->classic_low = low_page;
    dev->hid[1].configuration = 1;
    geometry(1024, 768);
    mouse(15,15);
    send(PT_INPUT_ABSOLUTE, 720, 500, 1);
    send(PT_INPUT_ABSOLUTE, 920, 640, 1);
    send(PT_INPUT_ABSOLUTE, 920, 640, 0);
    send(PT_INPUT_ABSOLUTE, 512, 384, 0);
    ticks(450);
    edge(0, 1, 720, 500); edge(1, 0, 920, 640);
    assert(edges == 2 && x == 512 && y == 384);
    divisor = 3; /* an isolated one-count report cannot move this pointer */
    send(PT_INPUT_RELATIVE, 1, -1, 1);
    send(PT_INPUT_RELATIVE, 0, 0, 0);
    ticks(150);
    edge(2, 1, 513, 383); edge(3, 0, 513, 383);
    send(PT_INPUT_RELATIVE, 2, 2, 0);
    ticks(175);
    assert(x == 515 && y == 385 && !dev->classic_on);
    divisor = 1; frozen = 1;
    send(PT_INPUT_ABSOLUTE, 1000, 100, 1);
    ticks(200);
    assert(edges == 4 && !dev->classic_on && !dev->classic_queued);
    frozen = 0;
    send(PT_INPUT_ABSOLUTE, 2, 10, 1);
    send(PT_INPUT_RELEASE, 0, 0, 0);
    ticks(4);
    assert(edges == 4 && !dev->classic_on && !buttons);
    send(PT_INPUT_ABSOLUTE, 980, 710, 1);
    ticks(1);
    geometry(640, 480);
    ticks(3);
    assert(edges == 4 && !dev->classic_on);
    mouse(100,100);
    send(PT_INPUT_ABSOLUTE, 600, 400, 1);
    ticks(1);
    pt_write_be(low + 0xd0, 2, 0xffff); /* the game reads raw relative input */
    send(PT_INPUT_RELATIVE, 5, -3, 0);
    ticks(6);
    int stop_x = x, stop_y = y;
    ticks(25);
    assert(edges == 4 && !dev->classic_on && x == stop_x && y == stop_y);
    pt_write_be(low + 0xd0, 2, 0);
    low[0xcf] = 0; /* an uncoupled or non-Classic guest keeps the original absolute HID values */
    dev->hid[2].configuration = 1;
    send(PT_INPUT_ABSOLUTE, 320, 240, 1);
    ticks(1);
    assert(dev->hid[2].x == 16383 && dev->hid[2].y == 16383 && dev->hid[2].buttons == 1);
    assert(!pt_devices_close(dev));
    free(dev);
    pt_event_destroy(&event);
    pt_pic_destroy(&pic);
    puts("PASS: Classic click and drag hit their own pixels, scaled modes, slow/blocked mouse, release and raw capture");
}
