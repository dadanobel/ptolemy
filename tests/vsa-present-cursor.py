#!/usr/bin/env python3
"""Exercise the engine's display handoff after moving only the card cursor registers."""
import os
import re
import subprocess
import tempfile
from pathlib import Path

r = Path(__file__).resolve().parents[1]
source = (r / "src/firmware.c").read_text()
present = re.search(r"^static void vsa_present\(uint64_t now\) \{.*?^\}", source, re.M | re.S).group()
harness = r'''
#include "pt_vsa100_pair.h"
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <inttypes.h>
static PtVsa100 vsa_chip[2];
static PtVsa100Pair vsa;
static uint8_t ram[2][PT_VSA_RAM];
static int device, *radeon = &device;
static unsigned expect_x, expect_y, expect_w, expect_h, marker, count;
static void pt_radeon_monitor(int *card, const uint32_t *pixels, unsigned w, unsigned h) {
    assert(card == radeon && w == expect_w && h == expect_h);
    for (unsigned y=0; y<h; ++y)
        for (unsigned x=0; x<w; ++x)
            assert(pixels[y*w+x] == (x==expect_x && y==expect_y ? marker : 0u));
    ++count;
}
'''
test = r'''
static void io_reg(unsigned addr, uint32_t value) {
    assert(pt_vsa100_pair_mmio(&vsa, 0, 0, addr, 4, 1, &value)==PT_VSA_OK);
}
static void move(unsigned x, unsigned y) {
    expect_x=x; expect_y=y;
    io_reg(0x64, (x+63) | ((y+63)<<16));
}
int main(void) {
    for (unsigned i=0;i<2;i++)
        assert(pt_vsa100_init(&vsa_chip[i],ram[i],sizeof ram[i],NULL,0,NULL,0));
    assert(pt_vsa100_pair_attach(&vsa,&vsa_chip[0],&vsa_chip[1]));
    uint32_t cmd=2;
    assert(pt_vsa100_pair_config(&vsa,0,4,2,1,&cmd)==PT_VSA_OK);
    unsigned cur=0x700000;
    io_reg(0x60,cur); io_reg(0x6c,0xf08020);
    ram[0][cur]=ram[0][cur+8]=0x80;
    uint32_t video=129u | (3u<<18) | 1024u;
    io_reg(0x5c,video | 2u | (1u<<27));
    marker=0xf08020;
    uint64_t now=1000000000;
    for (unsigned mode=0;mode<2;mode++) {
        expect_w=mode?1024:640; expect_h=mode?768:480;
        io_reg(0x98,expect_w | (expect_h<<12));
        io_reg(0xe8,4*expect_w);
        move(expect_w/2,expect_h/2); vsa_present(now); now+=120000000;
        move(expect_w-1,expect_h-1); vsa_present(now); now+=120000000;
    }
    io_reg(0x5c,video);
    marker=0; vsa_present(now); assert(count==5);
    puts("present: both modes, center, edge, hidden and old position verified");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    src = tmp / "cursor.c"
    src.write_text(harness + "\n" + present + "\n" + test)
    exe = tmp / "cursor"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-I", str(r/"include"), str(src),
                    *map(str, sorted((r/"src").glob("vsa100*.c"))), "-lm", "-o", str(exe)], check=True)
    for enabled in ("0", "1"):
        env = dict(os.environ, PT_CLASSIC_LOG=enabled)
        result = subprocess.run([str(exe)],capture_output=True,text=True,env=env,check=True)
        assert ("cursor on 512,384" in result.stderr) == (enabled=="1")
        assert ("cursor off" in result.stderr) == (enabled=="1")
        print(result.stdout.strip())
