#!/usr/bin/env python3
"""Run the board timer callback against deterministic primary and secondary clocks."""
from pathlib import Path
import subprocess
import tempfile

tree = Path(__file__).resolve().parents[1]
firmware = (tree / "src/firmware.c").read_text()
start = firmware.index("static uint32_t spr(CPU *c, int n, int wr, uint32_t v)")
callback = firmware[start:firmware.index("\n}", start) + 2]
prefix = """
#include "ppc.h"
#include "platform.h"
#include <assert.h>
static CPU first, second, *cpu1 = &second;
static PtClock clock_model, clock1;
static uint64_t current, tb_held;
static int tb_on = 1, alarms, kicks;
static uint64_t now_ns(void) { return current; }
static uint64_t fast_tb(CPU *c) { (void)c; return tb_on ? pt_clock_tb(&clock_model) : tb_held; }
static void clock_move(PtClock *k, uint64_t now) { pt_clock_update(k, now); }
static void kick(CPU *c) { assert(c == cpu1); kicks++; }
static void schedule_alarm(void) { alarms++; }
static void sync_fast_clocks(void) { assert(0); }
static void sync_fast_clock(CPU *c) { (void)c; assert(0); }
"""
checks = """
int main(void) {
    pt_clock_init(&clock_model, 0);
    pt_clock_init(&clock1, 0);
    assert(spr(&first, 22, 1, 31) == 31);
    assert(spr(&second, 22, 1, 7) == 7 && alarms == 2);
    current = 80;
    assert(spr(&second, 22, 0, 0) == 5 && !kicks);
    tb_held = pt_clock_tb(&clock_model);
    tb_on = 0;
    current = 280;
    assert(spr(&second, 22, 0, 0) == 0 && !kicks);
    current = 320;
    assert(spr(&second, 22, 0, 0) == UINT32_MAX && kicks == 1);
    assert(spr(&first, 22, 0, 0) == 23 && !clock_model.dec_pending);
    assert(clock1.dec_pending && alarms == 6);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    source, binary = Path(tmp) / "fixture.c", Path(tmp) / "fixture"
    source.write_text(prefix + callback + checks)
    subprocess.run(["cc", "-std=gnu11", "-D_DARWIN_C_SOURCE", "-I" + str(tree / "include"),
                    "-I" + str(tree / "epicycle"), str(source), str(tree / "src/platform.c"),
                    "-pthread", "-o", str(binary)], check=True)
    subprocess.run([binary], check=True)
print("PASS: board DEC, per-CPU deadlines, IRQ and continued count with timebase gated")
