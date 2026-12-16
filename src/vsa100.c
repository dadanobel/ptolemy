/* SPDX-License-Identifier: GPL-2.0-or-later */
/* 3dfx Napalm r1.13. Section numbers refer to the body, whose numbering
 * after the command FIFO differs from that of the contents page. */
#include "pt_vsa100.h"
#include "pt_vsa100_gpu.h"
#include "vsa100_yuv.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define IO(a) v->io[(a) >> 2]
#define CFG(a) v->pci[(a) >> 2]
enum {
    STATUS = 0,
    PCIINIT = 4,
    LFBCTRL = 12,
    MISC0 = 16,
    MISC1 = 20,
    PLL = 64,
    DACADDR = 80,
    DACDATA = 84,
    VID = 92,
    SERIAL = 120,
    LINE = 148,
    SIZE = 152,
    DESKTOP = 228,
    STRIDE = 232
};
static uint32_t mask(unsigned n) { return n == 4 ? UINT32_MAX : (1u << (8 * n)) - 1; }
static int valid(unsigned a, unsigned n, const uint32_t *p) {
    return p && (n == 1 || n == 2 || n == 4) && !(a & (n - 1));
}
int pt_vsa100_reject(PtVsa100 *v, unsigned region, uint32_t off, int wr) {
    v->unknown[region]++;
    if (v->log_count < PT_VSA_LOG)
        v->log[v->log_count++] = (PtVsaAccess){off, (uint8_t)region, (uint8_t)!!wr};
    return PT_VSA_REJECT;
}
int pt_vsa100_init(PtVsa100 *v, uint8_t *ram, size_t bytes, const uint8_t *rom, size_t nr,
                   const uint8_t *edid, size_t ne) {
    if (!v || !ram || bytes < PT_VSA_RAM || nr > 65536 || (nr && !rom) || ne > 256 || (ne && !edid))
        return 0;
    memset(v, 0, sizeof *v);
    const char *trace = getenv("PT_VSA_2D_LOG");
    v->blt.trace = trace && strcmp(trace, "1") == 0;
    if (v->blt.trace)
        fputs("voodoo5 2d-log: armed\n", stderr);
    v->r3[0x214 / 4] = UINT32_MAX;
    v->ram = ram;
    v->rom = rom;
    v->rom_size = nr;
    v->edid = edid;
    v->edid_size = ne;
    CFG(0) = 0x0009121a;
    CFG(4) = 0x00100000;
    CFG(8) = 0x03000001;
    CFG(0x10) = 0xf8000000;
    CFG(0x14) = 0xf8000008;
    CFG(0x18) = 0xffffff01;
    CFG(0x2c) = 0x0009121a; /* Mac ROM strap bytes at 0xfff8, PCI little endian. */
    CFG(0x30) = 0xffff0000;
    CFG(0x34) = 0x60;
    CFG(0x3c) = 0x105;
    CFG(0x40) = 0x301;
    CFG(0x60) = 0x00210001; /* Section 16.37: DSI, revision 1, capability 1. */
    IO(PCIINIT) = 0x01800040;
    IO(8) = 0x40000000;
    v->tile_ctrl = 0xa2200;
    v->strap1 = 1u << 22;
    IO(0x28) = 0x604;
    IO(MISC1) = 1u << 25;                         /* 64 KiB ROM, PCI. */
    v->vip2vmi = 0x80001;
    IO(0x18) = 0x00579d29u | 3u << 27 | 1u << 30; /* four 64-Mbit SDRAMs, 32 MiB. */
    IO(0x1c) = 0x40002200;
    IO(0x24) = 0xbfb;
    IO(SERIAL) = 0x03180020;
    v->dac_mask = 255;
    pt_vsa100_fifo_reset(v);
    return 1;
}
static uint32_t aperture(unsigned d) {
    static const uint32_t mib[] = {128, 256, 512, 1024, 64, 32, 16, 8, 4};
    return d < sizeof mib / sizeof *mib ? mib[d] << 20 : 0;
}
static uint32_t status(const PtVsa100 *v);
int pt_vsa100_config(PtVsa100 *v, unsigned a, unsigned n, int wr, uint32_t *p) {
    if (!v || !valid(a, n, p) || a >= 256)
        return PT_VSA_REJECT;
    pt_vsa100_view_reclaim(v);
    pt_vsa100_view_unlend(v);
    unsigned reg = a & ~3u, shift = (a & 3) * 8;
    uint32_t lanes = mask(n) << shift, bits = wr ? (*p & mask(n)) << shift : 0, old = CFG(a), allow = 0;
    switch (reg) {
    case 0:
    case 8:
    case 0x34:
    case 0x44:
    case 0x60:
        break;
    case 4:
        allow = 0x23;
        if (wr)
            old &= ~(bits & 0x80000000u);
        break;
    case 12:
        allow = 0xffff;
        old = (old & ~0x00800000u) | ((CFG(0x40) >> 28 & 1u) << 23);
        break;
    case 0x10:
    case 0x14: {
        unsigned size = aperture(CFG(0x48) >> (reg == 0x14 ? 4 : 0) & 15);
        allow = size ? ~(size - 1u) : 0;
        break;
    }
    case 0x18:
        allow = ~((256u << ((CFG(0x48) >> 8) & 3)) - 1u);
        break;
    case 0x1c:
    case 0x20:
    case 0x24:
    case 0x28:
    case 0x38:
        break; /* Standard PCI reserved space reads zero. */
    case 0x2c:
        allow = IO(MISC1) & 8 ? UINT32_MAX : 0;
        break;
    case 0x30:
        allow = 0xffff0001u;
        break;
    case 0x3c:
        allow = 255;
        break;
    case 0x40:
        allow = 0x7fffff00u;
        break;
    case 0x48:
        allow = 0x0fffffffu;
        break;
    case 0x4c:
        old = status(v);
        break;
    case 0x50:
        allow = UINT32_MAX;
        break;
    case 0x54:
    case 0x58:
    case 0x5c:
        break; /* PCI strapping hides AGP capabilities. */
    case 0x64:
        /* Section 16.38 only accepts D0 and D3 power states. */
        allow = ((bits & 3) == 0 || (bits & 3) == 3) ? 3u : 0u;
        break;
    case 0x80:
        allow = 0x030fffff;
        break;
    case 0x84:
        allow = UINT32_MAX;
        break;
    case 0x88:
        allow = 0xffff;
        break;
    case 0x8c:
        allow = 0x1fffffff;
        break;
    case 0x90:
        allow = 0xffff7fff;
        break;
    case 0x94:
        allow = 0xfffffff0;
        break;
    case 0xac:
        allow = 0x17ff;
        break;
    default:
        return pt_vsa100_reject(v, PT_VSA_PCI, a, wr);
    }
    if (wr)
        CFG(a) = (old & ~(allow & lanes)) | (bits & allow & lanes);
    else
        *p = (old >> shift) & mask(n);
    return PT_VSA_OK;
}

/* EDID EEPROM on DDC. The slave changes SDA only during SCL low. */
enum { D_IDLE, D_ADDRESS, D_OFFSET, D_RX_ACK, D_TX, D_TX_ACK };
static void ddc_tx_bit(PtVsa100 *v) {
    v->ddc_low = !(v->edid[v->ddc_offset % v->edid_size] & (0x80u >> v->ddc_count));
}
static void ddc(PtVsa100 *v, uint32_t old, uint32_t x) {
    unsigned scl = x >> 19 & 1, sda = x >> 20 & 1, prevclk = old >> 19 & 1, prevdata = old >> 20 & 1;
    if (!(x & (1u << 18))) {
        v->ddc_state = D_IDLE;
        v->ddc_low = 0;
        return;
    }
    if (scl && prevclk && sda != prevdata && !v->ddc_low) {
        v->ddc_state = sda ? D_IDLE : D_ADDRESS;
        v->ddc_count = v->ddc_byte = 0;
        return;
    }
    if (scl == prevclk)
        return;
    if (scl) {
        switch (v->ddc_state) {
        case D_ADDRESS:
        case D_OFFSET:
            v->ddc_byte = (uint8_t)((v->ddc_byte << 1) | sda);
            if (++v->ddc_count == 8) {
                if (v->ddc_state == D_ADDRESS) {
                    v->ddc_ack = v->edid_size && (v->ddc_byte >> 1) == 0x50;
                    v->ddc_next = !v->ddc_ack ? D_IDLE : (v->ddc_byte & 1 ? D_TX : D_OFFSET);
                } else {
                    v->ddc_offset = v->ddc_byte;
                    v->ddc_ack = 1;
                    v->ddc_next = D_IDLE;
                }
                v->ddc_state = D_RX_ACK;
                v->ddc_count = 0;
            }
            break;
        case D_RX_ACK:
            v->ddc_count = 1;
            break;
        case D_TX:
            ++v->ddc_count;
            break;
        case D_TX_ACK:
            v->ddc_next = sda ? D_IDLE : D_TX;
            v->ddc_count = 1;
            break;
        default:
            break;
        }
    } else {
        switch (v->ddc_state) {
        case D_RX_ACK:
            if (!v->ddc_count) {
                v->ddc_low = v->ddc_ack;
                break;
            }
            v->ddc_low = 0;
            v->ddc_state = v->ddc_next;
            v->ddc_count = v->ddc_byte = 0;
            if (v->ddc_state == D_TX)
                ddc_tx_bit(v);
            break;
        case D_TX:
            if (v->ddc_count == 8) {
                v->ddc_low = 0;
                v->ddc_state = D_TX_ACK;
                v->ddc_count = 0;
                v->ddc_offset++;
            } else
                ddc_tx_bit(v);
            break;
        case D_TX_ACK:
            if (v->ddc_count) {
                v->ddc_state = v->ddc_next;
                v->ddc_count = 0;
                if (v->ddc_state == D_TX)
                    ddc_tx_bit(v);
            }
            break;
        default:
            break;
        }
    }
}
static uint32_t serial(const PtVsa100 *v) {
    uint32_t x = IO(SERIAL);
    unsigned sda = (x >> 20 & 1) && !v->ddc_low;
    return x | ((x >> 19 & 1) << 21) | (sda << 22) | ((x >> 24 & 3) << 26);
}

/* Raster time is advanced from the machine clock. Retain fractional pixel clocks across calls. */
static unsigned htotal(const PtVsa100 *v) {
    return (v->crtc[0] + ((v->crtc[0x1a] & 1) << 8) + 5) * ((v->seq[1] & 1) ? 8 : 9);
}
static unsigned vtotal(const PtVsa100 *v) {
    return 2u + v->crtc[6] + ((v->crtc[7] & 1) << 8) + ((v->crtc[7] & 32) << 4) + ((v->crtc[0x1b] & 1) << 10);
}
static unsigned vstart(const PtVsa100 *v) {
    return v->crtc[16] + ((v->crtc[7] & 4) << 6) + ((v->crtc[7] & 128) << 2) + ((v->crtc[0x1b] & 64) << 4);
}
static unsigned vduration(const PtVsa100 *v) { return 1 + ((v->crtc[17] - vstart(v) - 1) & 15); }
static int sync_active(const PtVsa100 *v) {
    unsigned total = vtotal(v), start = vstart(v), line = (unsigned)(v->phase / htotal(v)) % total;
    return (IO(VID) & 1) && start < total && (line + total - start) % total < vduration(v);
}
/* The status register: FIFO room (always the most, 31), vertical retrace, swaps pending, and busy while a command FIFO
 * holds words. */
static uint32_t status(const PtVsa100 *v) {
    uint32_t bits = 31u | ((unsigned)!sync_active(v) << 6) | (v->raster.pending << 28);
    for (unsigned i = 0; i < 2; ++i) {
        unsigned base = 8 + 12 * i;
        if ((v->cmd[base + 1] & 0x100) && (v->cmd[base + 9] || v->fifo[i].call))
            bits |= (1u << 9) | (1u << (11 + i));
    }
    return bits;
}
static uint64_t pll_hz(uint32_t p) {
    return UINT64_C(14318180) * ((p >> 8 & 255) + 2) / (((p >> 2 & 63) + 2) << (p & 3));
}
uint64_t pt_vsa100_pixel_hz(const PtVsa100 *v) { return pll_hz(IO(PLL)); }
static int crossed(uint64_t phase, uint64_t ticks, uint64_t edge, uint64_t period) {
    uint64_t d = (edge + period - phase) % period;
    return ticks >= (d ? d : period);
}
/* The bytes of a shown surface from its start: rows of the stride, or bands of 32 rows of tiles (tiled() below). */
static uint32_t shown(uint32_t stride, uint64_t rows, unsigned tile) {
    uint64_t n = tile ? (rows + 31) / 32 * stride * 4096 : rows * stride;
    return n < PT_VSA_RAM ? (uint32_t)n : PT_VSA_RAM;
}
void pt_vsa100_clock(PtVsa100 *v, uint64_t ns) {
    if (!v->clock_started) {
        v->clock_started = 1;
        v->now_ns = ns;
        return;
    }
    if (ns <= v->now_ns)
        return;
    uint64_t dt = ns - v->now_ns;
    v->now_ns = ns;
    pt_vsa100_fifo_clock(v, dt, pll_hz(IO(0x44)));
    if (v->genlock) {
        /* The master's retraces (the caller clocked it first). Its own CRTC timing - a driver may leave the slave's
         * PLL and timing at the power-on values, 4.6 times the master's retraces - swapped each frame of the slave's
         * as it ended, a frame or more apart from the master's, and the picture showed bands of two frames. The
         * shown surfaces go back with the picture (picture_touch) or the master's retrace. */
        uint64_t now = v->genlock->retraces;
        if (now != v->genlock_seen) {
            v->retraces += now - v->genlock_seen;
            v->genlock_seen = now;
            pt_vsa100_swap_tick(v);
        }
        return;
    }
    /* The CRTC's timing runs whether the video processor shows anything or not (vidProcCfg bit 0 gates the output, not
     * the sync generator); only the timing reset (miscInit0 0x90) stops it. With the beam stopped while the video
     * processor was off, a synchronized swap queued before a mode change waited for a retrace that never came: the
     * command FIFO stalled behind it, the status register stayed busy and the driver spun on it. */
    if (IO(MISC0) & 0x90)
        return;
    int shown_on = IO(VID) & 1;
    unsigned h = htotal(v), total = vtotal(v), s = vstart(v);
    uint64_t period = (uint64_t)h * total;
    /* Divide in wide arithmetic so a long pause cannot wrap before reducing the beam phase. */
    __uint128_t scaled = (__uint128_t)dt * pt_vsa100_pixel_hz(v) + v->fraction;
    __uint128_t ticks = scaled / 1000000000;
    v->fraction = (uint64_t)(scaled % 1000000000);
    v->phase %= period;
    if (s < total) {
        uint64_t before = v->retraces;
        v->retraces += (uint64_t)(ticks / period) +
                       crossed(v->phase, (uint64_t)(ticks % period), (uint64_t)s * h, period);
        if (v->retraces != before && shown_on && !v->picture_touch) {
            /* What the screen shows is in the memory once a frame, swap or no swap: a batch drawing into a shown
             * surface - the desktop, the overlay - is drawn. Double-buffered 3D draws into the back buffer and its batch
             * goes on (UT 348: 796 of 1 239 batches ended at a retrace, u758zzj4's trace). */
            uint32_t mode = IO(VID), from = IO(0x9c), to = IO(0xa0), dy = (mode & (1u << 15)) ? IO(0xac) & 0xfffff : 1u << 20;
            uint64_t last = (uint64_t)((to >> 12 & 4095) - (from >> 12 & 4095)) * dy + ((IO(0xe0) & 0x7ffffu) << 1);
            if (mode & 128)
                pt_vsa100_gpu_touch(v, IO(DESKTOP), shown(IO(STRIDE) & 32767, IO(SIZE) >> 12 & 2047, mode >> 24 & 1));
            if (mode & 256) /* the overlay's rows to the last one its window samples (overlay()) */
                pt_vsa100_gpu_touch(v, IO(0xfc), shown(IO(STRIDE) >> 16 & 0x7fff, (last >> 20) + 1, mode >> 25 & 1));
        }
        pt_vsa100_swap_tick(v);
        uint64_t n = ticks >= period ? period : (uint64_t)ticks;
        unsigned event[2] = {s, (s + vduration(v)) % total};
        /* VGA misc-output bit 7 selects a negative vertical sync pulse. */
        for (unsigned i = 0; i < 2; i++) {
            unsigned en = 2 + (i ^ (v->vgamisc >> 7));
            if ((v->intr & (1u << en)) && crossed(v->phase, n, (uint64_t)event[i] * h, period))
                v->intr |= 1u << (en + 6);
        }
    }
    if (v->intr & 3) {
        unsigned cw = (v->seq[1] & 1) ? 8 : 9;
        unsigned start = v->crtc[4] + ((v->crtc[0x1a] & 64) << 2);
        unsigned end = start + 1 + ((v->crtc[5] - start - 1) & 31);
        for (unsigned i = 0; i < 2; i++) {
            unsigned en = i ^ ((v->vgamisc >> 6) & 1);
            if ((v->intr & (1u << en)) &&
                crossed(v->phase % h, ticks >= h ? h : (uint64_t)ticks, ((i ? end : start) * cw) % h, h))
                v->intr |= 1u << (en + 6);
        }
    }
    v->phase = (v->phase + (uint64_t)(ticks % period)) % period;
}
int pt_vsa100_irq_line(const PtVsa100 *v) {
    return !!((IO(PCIINIT) & (1u << 18)) &&
              ((v->intr & ((v->intr & 63) << 6)) || ((v->intr & (5u << 20)) == (5u << 20))));
}
/* intrCtrl: a read gives the interrupt bits and, in bit 31, the line inverted; a write sets the enables, and with bit
 * 31 set clears the status bits written as 0. */
static int intr_access(PtVsa100 *v, int wr, uint32_t *p, uint32_t lanes) {
    if (!wr) {
        *p = v->intr | ((uint32_t)!pt_vsa100_irq_line(v) << 31);
        return PT_VSA_OK;
    }
    const uint32_t enables = 0x0530003f;
    v->intr = (v->intr & ~(enables & lanes)) | (*p & enables & lanes);
    if ((*p & lanes) & 0x80000000)
        v->intr &= ~(~*p & lanes & 0x4ac00fc0);
    return PT_VSA_OK;
}
/* Mac Voodoo 5 firmware console, before Open Firmware installs its console colors.
 * Board code calls this once on the display master, after power-on. */
void pt_vsa100_boot_display(PtVsa100 *v) {
    const unsigned width = 640, height = 480;
    IO(PCIINIT) = 0x01800320;
    IO(MISC1) |= 1; /* Correct the host CLUT address polarity, section 17.6. */
    IO(0x28) = 0x1344; /* Extended VGA registers and 8-bit DAC components. */
    IO(0x2c) = 0;
    IO(PLL) = 0x727d;  /* Pixel clock 25.165286 MHz. */
    IO(0x44) = 0xe721; /* Graphics clock 166.806797 MHz. */
    IO(0x4c) = 0;
    IO(SIZE) = width | (height << 12);
    IO(0x9c) = 0;
    IO(0xa0) = (width - 1) | ((height - 1) << 12);
    IO(STRIDE) = width;
    IO(DESKTOP) = 0;
    IO(VID) = 0x81;
    v->tile_ctrl = 1024 | (10u << 16); /* First tiled page is at 4 MiB. */
    v->tile_select = 0;

    v->vga_enable = 1;
    v->vgamisc = 0xcf;
    v->seq[0] = 3;
    v->seq[1] = 1; /* Eight pixels per character clock. */

    /* Napalm section 5.6: 100 character clocks per row, 525 rows per frame. */
    v->crtc[0] = 100 - 5;
    v->crtc[1] = v->crtc[2] = width / 8 - 1;
    v->crtc[3] = 0x80 | (99 & 31); /* Enable readback of vertical sync timing. */
    v->crtc[4] = 82;
    v->crtc[5] = 0x80 | (94 & 31);
    v->crtc[6] = (525 - 2) & 255;
    v->crtc[7] = 0x3e; /* High bits of total, display, sync, blank and line compare. */
    v->crtc[9] = 0x40;
    v->crtc[0x10] = 490 & 255;
    v->crtc[0x11] = 0x20 | (492 & 15); /* CRTC unlocked, legacy retrace interrupt disabled. */
    v->crtc[0x12] = v->crtc[0x15] = (height - 1) & 255;
    v->crtc[0x16] = (525 - 1) & 255;
    v->crtc[0x17] = 0x80;
    v->crtc[0x1a] = 0x20; /* Horizontal blank end bit 6. */
    v->ci = 0x17;

    v->attr[0x10] = 1;
    v->attr[0x12] = 15;
    v->ai = 0x34;
    v->attr_data = 1;
    for (unsigned i = 0; i < 256; ++i)
        v->palette[i] = (255 - i) * 0x010101u;
    v->dac_state = 3; /* VGA palette left in write mode at entry zero. */
}
/* The VGA ports (B0h-DFh of the I/O space): CRTC, sequencer, graphics and attribute controllers, the DAC. */
static int vga(PtVsa100 *v, unsigned off, int wr, uint32_t *p) {
    uint8_t *slot = NULL;
    unsigned x = wr ? (*p & 255) : 0;
    switch (off) {
    case 0xb4:
    case 0xd4:
        slot = &v->ci;
        break;
    case 0xb5:
    case 0xd5:
        slot = &v->crtc[v->ci];
        break;
    case 0xc4:
        slot = &v->si;
        break;
    case 0xc5:
        slot = &v->seq[v->si & 7];
        break;
    case 0xce:
        slot = &v->gi;
        break;
    case 0xcf:
        slot = &v->gfx[v->gi & 15];
        break;
    case 0xc0:
        if (!wr) {
            *p = v->ai;
            return PT_VSA_OK;
        }
        if (v->attr_data)
            v->attr[v->ai & 31] = x;
        else
            v->ai = x;
        v->attr_data ^= 1;
        return PT_VSA_OK;
    case 0xc1:
        if (wr)
            break;
        slot = &v->attr[v->ai & 31];
        break;
    case 0xc3:
        if (wr)
            v->vga_enable = x & 1;
        else
            *p = v->vga_enable;
        return PT_VSA_OK;
    case 0xca:
        if (!wr) {
            *p = v->vga_feature;
            return PT_VSA_OK;
        }
        break;
    case 0xc2:
        if (wr)
            v->vgamisc = x;
        else
            *p = (pt_vsa100_irq_line(v) ? 128u : 0u) | (v->edid_size ? 16u : 0u);
        return PT_VSA_OK;
    case 0xcc:
        if (!wr)
            slot = &v->vgamisc;
        break;
    case 0xba:
    case 0xda:
        if (wr) {
            v->vga_feature = x & 15;
            return PT_VSA_OK;
        }
        if (!wr) {
            unsigned h = htotal(v),
                     visible_h = (v->crtc[1] + ((v->crtc[0x1a] & 4) << 6) + 1) * ((v->seq[1] & 1) ? 8 : 9);
            unsigned visible_v = v->crtc[18] + ((v->crtc[7] & 2) << 7) + ((v->crtc[7] & 64) << 3) +
                                 ((v->crtc[0x1b] & 4) << 8) + 1;
            *p = 4u | (sync_active(v) ? 8u : 0u) | (v->phase % h >= visible_h || v->phase / h >= visible_v);
            v->attr_data = 0;
            return PT_VSA_OK;
        }
        break;
    case 0xc6:
        slot = &v->dac_mask;
        break;
    case 0xc7:
        if (wr) {
            v->dac_ri = x;
            v->dac_rpart = 0;
            v->dac_state = 0;
        } else
            *p = v->dac_state;
        return PT_VSA_OK;
    case 0xc8:
        if (wr) {
            v->dac_wi = x;
            v->dac_wpart = 0;
            v->dac_state = 3;
        } else
            *p = v->dac_wi;
        return PT_VSA_OK;
    case 0xc9: {
        uint8_t *part = wr ? &v->dac_wpart : &v->dac_rpart, *index = wr ? &v->dac_wi : &v->dac_ri;
        unsigned shift = 16 - 8 * (*part);
        uint32_t *entry = &v->palette[*index];
        if (wr) {
            if (!(IO(0x28) & 4))
                x = ((x & 63) << 2) | ((x >> 4) & 3);
            *entry = (*entry & ~(255u << shift)) | (x << shift);
        } else {
            *p = *entry >> shift & 255;
            if (!(IO(0x28) & 4))
                *p >>= 2;
        }
        if (++*part == 3) {
            *part = 0;
            ++*index;
        }
        return PT_VSA_OK;
    }
    }
    if (!slot)
        return pt_vsa100_reject(v, PT_VSA_IO, off, wr);
    if (wr)
        *slot = x;
    else
        *p = *slot;
    return PT_VSA_OK;
}
/* The I/O registers (at the start of BAR0, repeating every 256 bytes, and in the I/O BAR): display, PLL, DAC and video
 * registers, DDC, interrupts, the VGA ports when `ports` (the I/O BAR). */
static int registers(PtVsa100 *v, unsigned a, unsigned n, int wr, uint32_t *p, int ports) {
    unsigned reg = a & ~3u, shift = (a & 3) * 8;
    uint32_t lanes = mask(n) << shift;
    if (a >= 0xb0 && a < 0xe0) {
        if (!ports)
            return pt_vsa100_reject(v, PT_VSA_IO, a, wr);
        uint32_t result = 0;
        for (unsigned i = 0; i < n; i++) {
            uint32_t b = wr ? *p >> (8 * i) : 0;
            int rc = vga(v, a + i, wr, &b);
            if (rc != PT_VSA_OK)
                return rc;
            result |= (b & 255) << (8 * i);
        }
        if (!wr)
            *p = result;
        return PT_VSA_OK;
    }
    uint32_t old = IO(reg), val = wr ? (old & ~lanes) | ((*p << shift) & lanes) : old;
    uint32_t allow = UINT32_MAX;
    switch (reg) {
    case STATUS:
        if (wr)
            v->intr &= ~0x4ac00fc0u;
        old = status(v);
        allow = 0;
        break;
    case PCIINIT:
    case 0x08:
    case 0x18:
    case 0x1c:
    case 0x20:
    case 0x24:
    case 0x28:
    case 0x2c:
        break;
    case LFBCTRL:
        old = v->tile_select ? v->tile_compare : v->tile_ctrl;
        if (wr) {
            uint32_t x = (old & ~lanes) | ((*p << shift) & lanes);
            if (!(x & (1u << 30))) {
                if (x >> 31)
                    v->tile_compare = x & 0xffff;
                else
                    v->tile_ctrl = x & 0x1ffffff;
            }
            v->tile_select = x >> 29 & 1;
        }
        allow = 0;
        break;
    case MISC0:
        if (wr) {
            if (val & 1) {
                memset(v->r3, 0, sizeof v->r3);
                unsigned chip_id = v->raster.chip_id;
                memset(&v->raster, 0, sizeof v->raster);
                memset(&v->texture, 0, sizeof v->texture);
                v->raster.chip_id = chip_id;
                const char *trace = getenv("PT_VSA_2D_LOG");
    v->blt.trace = trace && strcmp(trace, "1") == 0;
    if (v->blt.trace)
        fputs("voodoo5 2d-log: armed\n", stderr);
    v->r3[0x214 / 4] = UINT32_MAX;
            }
            /* Bit 1 resets the PCI FIFO and data packer only (Napalm r1.13 section 17.5); the command FIFO
             * registers reset through miscInit1 bit 19 (section 17.6). */
            if (val & 32) {
                static unsigned shown; /* development: what a 2D reset clears (Finder text after Carmageddon) */
                if (shown++ < 6) {
                    fprintf(stderr, "voodoo5 2d reset %u:", shown);
                    for (unsigned i = 0; i < 128; i++)
                        if (v->r2[i])
                            fprintf(stderr, " %03x=%08x", i * 4, v->r2[i]);
                    fputc('\n', stderr);
                }
                unsigned trace = v->blt.trace;
                memset(v->r2, 0, sizeof v->r2);
                memset(&v->blt, 0, sizeof v->blt);
                v->blt.trace = trace; /* development: PT_VSA_2D_LOG survives a 2D reset */
            }
            if (val & 0x90)
                v->phase = v->fraction = 0;
        }
        break;
    case MISC1:
        if (IO(MISC0) & (1u << 30)) {
            /* Napalm r1.13 section 17.5: miscInit0[30] aliases this address to vip2vmiCtrl (section 17.7, default
             * 0x80001), which 3dfx's driver reads and writes. The register holds its value; the VIP-to-VMI module it
             * controls is not modelled. */
            if (wr)
                v->vip2vmi = (v->vip2vmi & ~lanes) | ((*p << shift) & lanes);
            else
                *p = v->vip2vmi >> shift & mask(n);
            return PT_VSA_OK;
        }
        if (wr && (val & (1u << 19)))
            pt_vsa100_fifo_reset(v);
        break;
    case 0x30:
        return pt_vsa100_dram_command(v, a & 3, n, wr, p);
    case 0x34: {
        /* Section 17.15 names srcBaseAddr here. Section 4 lists colorFore instead. */
        unsigned ri = 0x34 / 4;
        old = v->r2[ri];
        if (wr) {
            v->r2[ri] = (old & ~lanes) | ((*p << shift) & lanes);
        }
        allow = 0;
        break;
    }
    case 0x38:
        old = (IO(0x38) & 1) ? v->strap1 : 0x54442u;
        allow = 1;
        break;
    case 0x3c:
        allow = 0x07ff07ff;
        break;
    case 0x40:
    case 0x44:
    case 0x48:
        allow = 0xffff;
        break;
    case 0x4c:
        allow = 0x1f;
        break;
    case DACADDR:
        allow = 511;
        break;
    case DACDATA: {
        unsigned i = IO(DACADDR) & 511;
        old = v->palette[i];
        if (wr)
            v->palette[i] = ((old & ~lanes) | ((*p << shift) & lanes)) & 0xffffff;
        allow = 0;
        break;
    }
    case 0x58:
    case 0x68:
    case 0x6c:
        allow = 0xffffff;
        break;
    case VID:
        if (wr && (val & 1) != (old & 1))
            v->phase = v->fraction = 0;
        break;
    case 0x60:
    case DESKTOP:
    case 0xec:
    case 0xf0:
    case 0xf4:
        allow = 0x3ffffff;
        break;
    case 0x64:
        allow = 0x07ff07ff;
        break;
    case 0x70:
    case 0x7c:
    case 0x80:
    case 0x84:
    case 0x88:
    case 0x8c:
    case 0x90:
    case 0x9c:
    case 0xa0:
    case 0xa4:
    case 0xa8:
    case 0xac:
    case 0xe0:
    case STRIDE:
        break;
    case 0x74:
    case 0xfc:
        allow = 0;
        break;
    case SERIAL:
        old = serial(v);
        allow = ~((3u << 21) | (3u << 26));
        if (wr)
            ddc(v, IO(SERIAL), val);
        break;
    case LINE:
        old = (uint32_t)(v->phase / htotal(v)) % vtotal(v);
        allow = 0;
        break;
    case SIZE:
        allow = 0xffffff;
        break;
    case 0xf8:
        allow = 0x7fff;
        break;
    default:
        return pt_vsa100_reject(v, PT_VSA_IO, a, wr);
    }
    if (wr)
        IO(reg) = (IO(reg) & ~(allow & lanes)) | (val & lanes & allow);
    else
        *p = old >> shift & mask(n);
    return PT_VSA_OK;
}
int pt_vsa100_io(PtVsa100 *v, unsigned a, unsigned n, int wr, uint32_t *p) {
    if (!v || !valid(a, n, p))
        return PT_VSA_REJECT;
    if (!(CFG(4) & 1) || a >= 256)
        return PT_VSA_UNMAPPED;
    return registers(v, a, n, wr, p, 1);
}
static uint64_t tiled(uint32_t stride, unsigned x, unsigned y) {
    return ((uint64_t)(y / 32) * stride + x / 128) * 4096 + (y % 32) * 128 + x % 128;
}
typedef struct {
    uint32_t physical, alternate;
    unsigned owned, aa, depth, linear;
} LfbAddress;

/* Where a linear frame buffer byte lives: its chip's memory address (and its alternate in an AA buffer), whether this
 * chip owns it (SLI), the buffer it is in - after the lfbMemoryConfig tiling and the miscInit1 address swizzle. 0:
 * outside the card's memory. */
static int locate_lfb(const PtVsa100 *v, uint32_t x, int write, LfbAddress *m) {
    unsigned ctrl = v->tile_ctrl;
    uint32_t start = ((ctrl & 8191) | ((ctrl >> 23 & 3) << 13)) << 12;
    if (IO(MISC1) & (1u << 22)) {
        unsigned select = 28 - (IO(MISC1) >> 20 & 3);
        static const unsigned swizzle[] = {0, 3, 2, 1};
        x = (x & ~(3u << select)) ^ swizzle[(x >> select) & 3];
    }
    uint32_t edge = v->tile_compare & 32768 ? (v->tile_compare & 32767) << 12 : start;
    unsigned code = ctrl >> 13 & 7;
    /* The tiled aperture is addressed by its own lines (lfbMemoryTileCtrl's pitch), so it reaches past the
     * installed memory's size in BAR1: a 640x480 desktop at 0x1ec0000 with a 4096-byte pitch has its last lines at
     * 0x2000000-0x20a0000. Wrapped first, those writes landed on the command FIFO at 0x18000-0x118000 and faulted its
     * reader. Only an address that is not a line of the tiled aperture inside the memory wraps (below). */
    if (x >= edge && x >= start && code <= 4) {
        unsigned pitch_t = 1024u << code, y_t = (x - start) / pitch_t;
        /* In SLI a chip keeps every other band: line y of the aperture is its line about y / 2, inside the memory
         * where y is not - with two chips the second buffer's lines start past 32 MiB (Glide's hwcBufferLfbAddr:
         * the LFB line is the chip's line << 1). Tested unmapped, those reads wrapped to the linear memory and
         * read 0. */
        uint32_t sli_t = CFG(0x8c);
        if (sli_t & (1u << (write ? (v->fifo_dispatch ? 27 : 26) : 28))) {
            unsigned keep = (sli_t >> 16) & 255, mlog = sli_t >> 24 & 3;
            y_t = ((y_t >> mlog) & ~keep) | (y_t & keep);
        }
        if (start + tiled((ctrl >> 16) & 127, (x - start) % pitch_t, y_t) < PT_VSA_RAM)
            goto tiled_aperture;
    }
    /* An address past the installed memory wraps by its size (32 MiB a chip): a PCI memory cycle inside the BAR
     * completes. Napalm r1.13 does not say what lies past the installed SGRAM; the wrap is an assumption. u609:
     * Carmageddon follows a stale pointer to 0x02fe07xx and, refused, quit with a bus error. */
    x &= PT_VSA_RAM - 1;
    *m = (LfbAddress){.physical = x, .alternate = x, .owned = 1, .linear = x < edge};
    if (x < edge)
        return x < PT_VSA_RAM;
    if (code > 4 || x < start)
        return 0;
tiled_aperture:
    *m = (LfbAddress){.physical = x, .alternate = x, .owned = 1, .linear = 0};
    unsigned pitch = 1024u << code, dx = (x - start) % pitch, y = (x - start) / pitch;
    unsigned bit = write ? (v->fifo_dispatch ? 27 : 26) : 28;
    uint32_t sli = CFG(0x8c), aa = CFG(0x94);
    if (sli & (1u << bit)) {
        m->owned = (y & (sli & 255)) == ((sli >> 8) & 255);
        if (!m->owned)
            return 1;
        unsigned keep = (sli >> 16) & 255, mlog = sli >> 24 & 3;
        y = ((y >> mlog) & ~keep) | (y & keep);
    }
    uint64_t delta = tiled((ctrl >> 16) & 127, dx, y), primary = start + delta;
    if (primary >= PT_VSA_RAM)
        return 0;
    m->physical = m->alternate = (uint32_t)primary;
    uint32_t depth = CFG(0x90);
    m->depth = (x >> 12) >= (depth & 0x7fff) && (x >> 12) <= (depth >> 16);
    m->aa = !!(aa & (1u << bit));
    if (m->aa && (write || !m->depth)) {
        uint64_t secondary = (aa & 0x03fffff0) + delta;
        if (secondary >= PT_VSA_RAM)
            return 0;
        m->alternate = (uint32_t)secondary;
    }
    return 1;
}
/* The fast linear frame buffer. Below the tiled aperture a byte of BAR1 is a byte of the card's memory, the same
 * one whoever reads it: the guest can have such memory mapped instead of trapping on every access. What the guest
 * maps is a view: BAR1's bytes in its own order (miscInit1's byte swizzle turns the four bytes of a word round),
 * 16 KiB granules, each closed until the CPU faults on it. A fault copies the granule from the card's memory and
 * opens it - read-only for a read; when anything works on the card again, every open granule is closed and what the
 * CPU wrote goes back. So the card's memory is whole whenever the model looks at it, as with batches
 * (pt_vsa100_gpu.h), and nothing else in the model knows about the view. Not plain memory, and trapped as before:
 * the tiled aperture (with its scanline ownership and AA surfaces) and a command FIFO in the card's memory, whose
 * writes are counted one by one. */
static int lfb_linear(const PtVsa100 *v, uint32_t offset, uint32_t bytes, uint32_t *physical, unsigned *lane) {
    LfbAddress first, last;
    if (!locate_lfb(v, offset, 1, &first) || !locate_lfb(v, offset + bytes - 1, 1, &last) || !first.linear ||
        !last.linear)
        return 0;
    *lane = (first.physical ^ offset) & 3;
    *physical = first.physical & ~3u;
    return (last.physical | 3) - *physical == bytes - 1;
}
static int lfb_plain(const PtVsa100 *v, uint32_t offset, uint32_t bytes, uint32_t *physical, unsigned *lane) {
    return lfb_linear(v, offset, bytes, physical, lane) && !pt_vsa100_fifo_holds(v, *physical, bytes);
}
/* to[k] = from[k ^ lane]: the bytes of each word in the other's order. */
static void view_copy(uint8_t *to, const uint8_t *from, unsigned lane) {
    if (!lane) {
        memcpy(to, from, PT_VSA_VIEW_GRANULE);
        return;
    }
    for (unsigned k = 0; k < PT_VSA_VIEW_GRANULE; k += 4) {
        uint32_t x;
        memcpy(&x, from + k, 4);
        x = lane == 3   ? __builtin_bswap32(x)
            : lane == 2 ? x >> 16 | x << 16
                        : (x >> 8 & 0x00ff00ffu) | (x << 8 & 0xff00ff00u);
        memcpy(to + k, &x, 4);
    }
}
/* Every trapped access of the card comes through pt_vsa100_view_sync and every trapped byte of BAR1 through
 * view_refresh: the granule over a byte is found by the card's memory, not by a walk of the list (some hundred
 * granules while a frame is read back), and the list is walked only when the CPU may have written one. */
static void view_keep(PtVsaView *w, unsigned to, unsigned from) { /* an open granule moves up the list */
    w->granule[to] = w->granule[from];
    w->open[w->granule[to].physical / PT_VSA_VIEW_GRANULE] = (uint16_t)(to + 1);
}
static void view_shut(PtVsa100 *v, unsigned i) { /* granule i: closed, and what the CPU wrote back in the memory */
    PtVsaView *w = &v->view;
    w->protect(w->ctx, w->granule[i].offset, PT_VSA_VIEW_GRANULE, 0);
    if (w->granule[i].written) {
        view_copy(v->ram + w->granule[i].physical, w->bytes + w->granule[i].offset, w->granule[i].lane);
        w->dirty--;
    }
    w->open[w->granule[i].physical / PT_VSA_VIEW_GRANULE] = 0;
}
/* A command FIFO in the card's memory whose depth software bumps (cmdBaseSize bit 10; Glide on the Mac does, the
 * PowerPC's writes being no good for hole counting) is plain memory to the card until the bump: nothing counts the
 * writes. A granule wholly inside one is lent to the CPU for writing, in a read-only view too, and stays open
 * through everything that closes the others: the FIFO's reader takes each word it runs from the view
 * (pt_vsa100_view_fetch), so no write of a command word leaves the VM - Cinebench on the 3dfx OpenGL wrote 20 of
 * its 34 million trapped words there (u758zzj8). The granule goes back when the FIFO's registers or BAR1 change,
 * when a trapped access of BAR1 reads or writes its memory, and under another address of BAR1.
 * ponytail: the first and the last granule of a FIFO that does not start and end on 16 KiB stay trapped (6 % of
 * Glide's 256 KiB ring); lend them as ordinary granules when the view takes the guest's writes again. A word
 * written and not yet run is in the view only: the display, a blit or a texture that took a FIFO for its source
 * would see the word before it - on the card the FIFO runs behind the writes as well; and what the 2D or the 3D
 * engine drew into a lent granule would be lost when it goes back. */
static void unlend(PtVsa100 *v, uint32_t g) {
    PtVsaView *w = &v->view;
    uint32_t e = w->lent[g], at = e & ~(PT_VSA_VIEW_GRANULE - 1u);
    if (!e)
        return;
    if (e & 8) { /* a counted FIFO's: the words written so far are counted before the granule traps again */
        pt_vsa100_fifo_harvest(v);
        w->counted--;
    }
    w->protect(w->ctx, at, PT_VSA_VIEW_GRANULE, 0);
    view_copy(v->ram + g * PT_VSA_VIEW_GRANULE, w->bytes + at, e & 3);
    w->lent[g] = 0;
    w->lends--;
}
/* Takes back every granule lent to the CPU over these bytes of the card's memory. */
static void unlend_over(PtVsa100 *v, uint32_t physical, uint32_t bytes) {
    uint32_t last = bytes ? (physical + bytes - 1) / PT_VSA_VIEW_GRANULE : 0;
    for (uint32_t g = physical / PT_VSA_VIEW_GRANULE;
         v->view.lends && bytes && g < PT_VSA_RAM / PT_VSA_VIEW_GRANULE && g <= last; g++)
        unlend(v, g);
}
void pt_vsa100_view_unlend(PtVsa100 *v) {
    for (uint32_t g = 0; v && v->view.lends && g < PT_VSA_RAM / PT_VSA_VIEW_GRANULE; g++)
        unlend(v, g);
}
void pt_vsa100_view_fetch(PtVsa100 *v, uint32_t address) {
    uint32_t e = v && v->view.lends && address < PT_VSA_RAM ? v->view.lent[address / PT_VSA_VIEW_GRANULE] : 0;
    if (!e)
        return;
    const uint8_t *from = v->view.bytes + (e & ~(PT_VSA_VIEW_GRANULE - 1u)) + (address & (PT_VSA_VIEW_GRANULE - 4u));
    uint8_t *to = v->ram + (address & ~3u);
    for (unsigned k = 0; k < 4; k++)
        to[k] = from[k ^ (e & 3)];
}
void pt_vsa100_view_store(PtVsa100 *v, uint32_t address, uint32_t word) {
    uint8_t *to = v->ram + (address & ~3u);
    for (unsigned k = 0; k < 4; k++)
        to[k] = (uint8_t)(word >> 8 * k);
    uint32_t e = v->view.lends && address < PT_VSA_RAM ? v->view.lent[address / PT_VSA_VIEW_GRANULE] : 0;
    if (e)
        for (unsigned k = 0; k < 4; k++)
            v->view.bytes[(e & ~(PT_VSA_VIEW_GRANULE - 1u)) + (address & (PT_VSA_VIEW_GRANULE - 4u)) + (k ^ (e & 3))] =
                    to[k];
}
void pt_vsa100_view_reclaim(PtVsa100 *v) {
    PtVsaView *w = v ? &v->view : NULL;
    for (unsigned i = 0; w && i < w->held; i++)
        view_shut(v, i);
    if (w)
        w->held = 0;
}
/* The model is about to write `bytes` of the card's memory from `physical`: only granules over those bytes go stale.
 * Closing every granule on every write made each command FIFO write through BAR1 cost a protect call per open granule:
 * Cinebench with the view did ~4 times less work than trapping (u758zzk2c, u758zzk8c: 6.3 million FIFO writes in 420 s
 * against 27 million). */
static void view_close(PtVsa100 *v, uint32_t physical, uint32_t bytes) {
    PtVsaView *w = &v->view;
    if ((!w->held && !w->lends) || !bytes || physical >= PT_VSA_RAM)
        return;
    uint32_t last = physical + bytes - 1 < PT_VSA_RAM ? physical + bytes - 1 : PT_VSA_RAM - 1;
    unlend_over(v, physical, bytes);
    for (uint32_t g = physical / PT_VSA_VIEW_GRANULE; g <= last / PT_VSA_VIEW_GRANULE; g++)
        if (w->open[g]) {
            unsigned kept = 0;
            for (unsigned i = 0; i < w->held; i++)
                if (w->granule[i].physical / PT_VSA_VIEW_GRANULE == g)
                    view_shut(v, i);
                else
                    view_keep(w, kept++, i);
            w->held = kept;
        }
}
void pt_vsa100_view_close(PtVsa100 *v, uint32_t physical, uint32_t bytes) {
    if (v)
        view_close(v, physical, bytes);
}
/* The model wrote the card's byte at `physical`: an open granule over it shows the new byte (a granule maps 32-bit words
 * with the bytes of each swapped by XOR with its lane: view_copy). Closing it instead made a guest that writes and reads
 * the same granule fault on every read after every write - Cinebench: 6.35 million granules opened and shut in 330 s,
 * 31 s in faults and shutting, three times slower than trapping every access (u758zzm7). What the guest wrote through
 * a granule (PT_VSA_VIEW=rw) is in the memory before the model writes there (pt_vsa100_view_sync, pt_vsa100_mmio). */
static void view_refresh(PtVsa100 *v, uint32_t physical) {
    PtVsaView *w = &v->view;
    unsigned i = w->held && physical < PT_VSA_RAM ? w->open[physical / PT_VSA_VIEW_GRANULE] : 0;
    if (i--)
        w->bytes[w->granule[i].offset + ((physical & (PT_VSA_VIEW_GRANULE - 1u)) ^ w->granule[i].lane)] =
                v->ram[physical];
}
void pt_vsa100_view_sync(PtVsa100 *v) {
    PtVsaView *w = v ? &v->view : NULL;
    unsigned kept = 0;
    if (!w || !w->dirty)
        return;
    for (unsigned i = 0; w && i < w->held; i++)
        if (w->granule[i].written)
            view_shut(v, i);
        else
            view_keep(w, kept++, i);
    if (w)
        w->held = kept;
}
void pt_vsa100_view(PtVsa100 *v, uint8_t *bytes, uint32_t size, PtVsaViewProtect protect, void *ctx) {
    if (!v)
        return;
    pt_vsa100_view_reclaim(v);
    pt_vsa100_view_unlend(v);
    v->view = (PtVsaView){.bytes = protect ? bytes : NULL, .size = size, .protect = protect, .ctx = ctx};
}
int pt_vsa100_view_fault(PtVsa100 *v, uint32_t offset, int write) {
    PtVsaView *w = v ? &v->view : NULL;
    uint32_t at = offset & ~(PT_VSA_VIEW_GRANULE - 1u), physical;
    unsigned lane, i;
    /* Read-only view: a write traps (the access then reclaims every open granule first, pt_vsa100_mmio). Mac OS 9's
     * 3dfx OpenGL reads a whole frame back per frame - 534 720 trapped reads, ~1.07 s, in Cinebench (u758zzk4: the
     * View pane got a frame being read, the seam); the CPU's writes through the view made the Finder's icons vanish
     * (u758zzk1 B2, not found yet). */
    if (!w || !w->bytes || at >= w->size || w->size - at < PT_VSA_VIEW_GRANULE)
        return 0;
    /* A bumped command FIFO: lent, for good - on a write: a read makes no granule writable (the pair traps the
     * writes its other chip takes as well, pt_vsa100_pair_view_fault). */
    unsigned counted = 0;
    if (write && (CFG(4) & 2) && at < aperture(CFG(0x48) >> 4 & 15) &&
        lfb_linear(v, at, PT_VSA_VIEW_GRANULE, &physical, &lane) &&
        ((!v->fifo_mirror && !pt_vsa100_fifo_holds(v, physical, PT_VSA_VIEW_GRANULE) &&
          pt_vsa100_fifo_lends(v, physical, PT_VSA_VIEW_GRANULE)) ||
         (counted = pt_vsa100_fifo_counts(v, physical, PT_VSA_VIEW_GRANULE) ? 8 : 0))) {
        uint32_t g = physical / PT_VSA_VIEW_GRANULE;
        if (w->lent[g] == (at | 4 | counted | lane))
            return 2;
        /* lent under another address of BAR1, or open as an ordinary granule since before the FIFO was there */
        view_close(v, physical, PT_VSA_VIEW_GRANULE);
        pt_vsa100_gpu_touch(v, physical, PT_VSA_VIEW_GRANULE);
        view_copy(w->bytes + at, v->ram + physical, lane);
        if (w->protect(w->ctx, at, PT_VSA_VIEW_GRANULE, 3))
            return -1;
        w->lent[g] = at | 4 | counted | lane;
        w->lends++;
        w->counted += !!counted;
        return 1;
    }
    if (write && (w->read_only || v->fifo_mirror)) /* a mirror takes the other writes trapped (pair_mmio) */
        return 0;
    for (i = 0; i < w->held && w->granule[i].offset != at; i++) {
    }
    if (i < w->held) { /* open: a write to a granule that was read */
        if (!write || w->granule[i].written)
            return 2;
        if (w->protect(w->ctx, at, PT_VSA_VIEW_GRANULE, 3))
            return -1;
        w->granule[i].written = 1;
        w->dirty++;
        return 1;
    }
    if (!(CFG(4) & 2) || at >= aperture(CFG(0x48) >> 4 & 15) ||
        !lfb_plain(v, at, PT_VSA_VIEW_GRANULE, &physical, &lane))
        return 0;
    for (i = 0; i < w->held && w->granule[i].physical != physical; i++) {
    }
    if (i < w->held || w->held == PT_VSA_VIEW_HELD) /* the same memory under another address, or no room */
        pt_vsa100_view_reclaim(v);
    unlend_over(v, physical, PT_VSA_VIEW_GRANULE); /* a read of a FIFO's granule lent under another address */
    pt_vsa100_gpu_touch(v, physical, PT_VSA_VIEW_GRANULE);
    view_copy(w->bytes + at, v->ram + physical, lane);
    if (w->protect(w->ctx, at, PT_VSA_VIEW_GRANULE, write ? 3 : 1))
        return -1;
    w->granule[w->held].offset = at;
    w->granule[w->held].physical = physical;
    w->granule[w->held].lane = (uint8_t)lane;
    w->granule[w->held++].written = write != 0;
    w->dirty += write != 0;
    w->open[physical / PT_VSA_VIEW_GRANULE] = (uint16_t)w->held;
    return 1;
}
static uint32_t local_word(const PtVsa100 *v, uint32_t ptr) {
    const uint8_t *b = v->ram + (ptr & ~3u);
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
/* The average of a bit field over `count` words (AA samples), shifted down by `shift` and kept in its width. */
static uint32_t average_field(const uint32_t words[4], unsigned count, unsigned bit, unsigned width,
                              unsigned shift) {
    unsigned mask = (1u << width) - 1, total = 0;
    for (unsigned i = 0; i < count; i++)
        total += (words[i] >> bit) & mask;
    total >>= shift;
    return (total < mask ? total : mask) << bit;
}
/* Chapter 16.28-29: resolve components in native memory order before a PCI endian alias. */
int pt_vsa100_lfb_read(PtVsa100 *v, PtVsa100 *peer, uint32_t address, uint32_t peer_address, unsigned size,
                       uint32_t *value) {
    if (!v || !value || (size != 1 && size != 2 && size != 4) || (address & (size - 1)) ||
        (peer && (peer_address & (size - 1))))
        return PT_VSA_REJECT;
    pt_vsa100_view_sync(v); /* a read needs what the CPU wrote, not the granules closed */
    pt_vsa100_view_sync(peer);
    LfbAddress first, other;
    if (!locate_lfb(v, address, 0, &first))
        return pt_vsa100_reject(v, PT_VSA_LFB, address, 0);
    if (peer && !locate_lfb(peer, peer_address, 0, &other))
        return pt_vsa100_reject(peer, PT_VSA_LFB, peer_address, 0);
    if (!first.owned && (!peer || !other.owned))
        return PT_VSA_UNMAPPED;
    PtVsa100 *owner = first.owned ? v : peer;
    LfbAddress m = first.owned ? first : other;
    unlend_over(owner, m.physical & ~3u, 4); /* a lent granule: what the CPU wrote there */
    unlend_over(owner, m.alternate & ~3u, 4);
    pt_vsa100_gpu_touch(owner, m.physical & ~3u, 4);
    pt_vsa100_gpu_touch(owner, m.alternate & ~3u, 4);
    if (first.owned && peer && other.owned) {
        pt_vsa100_gpu_touch(peer, other.physical & ~3u, 4);
        pt_vsa100_gpu_touch(peer, other.alternate & ~3u, 4);
    }
    unsigned owner_addr = first.owned ? address : peer_address;
    uint32_t words[4] = {local_word(owner, m.physical)}, result = words[0];
    if (m.aa && !m.depth) {
        /* Both buffers of each chip, even at one address: the divide (by two, by four with two chips) counts them.
         * 3dfx's driver gives the secondary base and the tiled aperture the same page in 4x (two chips,
         * cfgAALfbCtrl dd6fe000, lfbMemoryTileCtrl 002076fe). Read once each, two words were divided by four - half
         * the colour. */
        unsigned count = 2;
        words[1] = local_word(owner, m.alternate);
        if (first.owned && peer && other.owned && other.aa) {
            words[count++] = local_word(peer, other.physical);
            words[count++] = local_word(peer, other.alternate);
        }
        uint32_t ctrl = owner->pci[0x94 / 4];
        unsigned format = ctrl >> 29 & 3, shift = 1 + (ctrl >> 31);
        if (format == 3)
            return pt_vsa100_reject(owner, PT_VSA_LFB, owner_addr, 0);
        result = 0;
        if (format == 2) {
            for (unsigned b = 0; b < 32; b += 8)
                result |= average_field(words, count, b, 8, shift);
        } else {
            for (unsigned b = 0; b < 32; b += 16) {
                unsigned g = format ? 5 : 6;
                result |= average_field(words, count, b, 5, shift) |
                          average_field(words, count, b + 5, g, shift) |
                          average_field(words, count, b + 5 + g, 5, shift);
                if (format)
                    result |= average_field(words, count, b + 15, 1, shift);
            }
        }
    }
    uint32_t out = 0;
    for (unsigned i = 0; i < size; i++) {
        LfbAddress lane;
        if (!locate_lfb(owner, owner_addr + i, 0, &lane) || !lane.owned ||
            (lane.physical & ~3u) != (m.physical & ~3u))
            return pt_vsa100_reject(owner, PT_VSA_LFB, owner_addr, 0);
        out |= ((result >> (8 * (lane.physical & 3))) & 255) << (8 * i);
    }
    *value = out;
    return PT_VSA_OK;
}
/* A linear frame buffer access without the pixel pipeline: each byte into its place (locate_lfb), only the bytes this
 * chip owns. */
static int raw_lfb(PtVsa100 *v, uint32_t a, unsigned n, int wr, uint32_t *p) {
    if (!wr)
        return pt_vsa100_lfb_read(v, NULL, a, 0, n, p);
    LfbAddress lane[4];
    for (unsigned i = 0; i < n; i++)
        if (!locate_lfb(v, a + i, 1, &lane[i]))
            return pt_vsa100_reject(v, PT_VSA_LFB, a, 1);
    /* The GPU's copies and the lent granules over the bytes of the access, once for their span (the bytes of one
     * access lie within a dword): per byte and lane it was eight GPU touches a word, and LFB words through the
     * command FIFO held the card's lock for milliseconds, the vCPU waiting behind it. Lanes further apart are
     * touched one by one, as before. */
    uint32_t lo[2] = {UINT32_MAX, UINT32_MAX}, hi[2] = {0, 0};
    for (unsigned i = 0; i < n; i++)
        if (lane[i].owned)
            for (unsigned k = 0; k < 2; k++) {
                uint32_t at = k ? lane[i].alternate : lane[i].physical;
                lo[k] = at < lo[k] ? at : lo[k];
                hi[k] = at + 1 > hi[k] ? at + 1 : hi[k];
            }
    int spans = lo[0] < hi[0] && hi[0] - lo[0] <= 4 && hi[1] - lo[1] <= 4;
    if (spans) {
        pt_vsa100_gpu_touch(v, lo[0], hi[0] - lo[0]);
        pt_vsa100_gpu_touch(v, lo[1], hi[1] - lo[1]);
        unlend_over(v, lo[0], hi[0] - lo[0]); /* a lent granule of a FIFO goes back first */
        unlend_over(v, lo[1], hi[1] - lo[1]);
    }
    for (unsigned i = 0; i < n; i++)
        if (lane[i].owned) {
            uint8_t b = (uint8_t)(*p >> (8 * i));
            if (!spans) {
                pt_vsa100_gpu_touch(v, lane[i].physical, 1);
                pt_vsa100_gpu_touch(v, lane[i].alternate, 1);
                unlend_over(v, lane[i].physical, 1);
                unlend_over(v, lane[i].alternate, 1);
            }
            v->ram[lane[i].physical] = b;
            view_refresh(v, lane[i].physical);
            if (lane[i].aa) {
                v->ram[lane[i].alternate] = b;
                view_refresh(v, lane[i].alternate);
            }
        }
    if (lane[0].owned && !v->fifo_dispatch && ((v->cmd[0x24 / 4] | v->cmd[0x54 / 4]) & 0x100)) {
        uint32_t at = lane[0].physical & ~(n - 1u);
        /* While the CPU writes a counted FIFO through lent granules, its trapped words are counted with those, in
         * the order the harvest finds them in memory, not here: counted at once, a word at the base after a JMP
         * wrapped the count (Napalm 13.1.1) past the end of the lap before still being written - a header written
         * after its packet - and those words were never counted, the reader past aMin. With no granule lent, at
         * once, as the card counts (holes); the words the CPU wrote through granules that went back the harvest
         * still counts. */
        if (!(n == 4 && v->view.counted && pt_vsa100_fifo_counts(v, at, 4)))
            pt_vsa100_fifo_written(v, at, n);
    }
    return PT_VSA_OK;
}
int pt_vsa100_lfb_pair_write(PtVsa100 *master, PtVsa100 *slave, uint32_t a, uint32_t remote, unsigned n,
                             uint32_t data) {
    if (!master || !slave || (n != 1 && n != 2 && n != 4) || ((a | remote) & (n - 1u)))
        return PT_VSA_REJECT;
    pt_vsa100_view_reclaim(master);
    pt_vsa100_view_reclaim(slave);
    LfbAddress byte;
    for (unsigned i = 0; i < n; i++) {
        if (!locate_lfb(master, a + i, 1, &byte))
            return pt_vsa100_reject(master, PT_VSA_LFB, a, 1);
        if (!locate_lfb(slave, remote + i, 1, &byte))
            return pt_vsa100_reject(slave, PT_VSA_LFB, remote, 1);
    }
    LfbAddress first;
    locate_lfb(master, a, 1, &first);
    raw_lfb(master, a, n, 1, &data);
    /* A word of a counted FIFO the master counts in the harvest's order, not at once (raw_lfb): the slave whose words
     * the harvest gives it (fifo_mirror) counts it then too - counted here as well, it was counted twice, the
     * slave's count ran past the lap's end and its reader into a word not written. */
    int deferred = master->fifo_mirror == slave && n == 4 && first.owned && master->view.counted &&
                   pt_vsa100_fifo_counts(master, first.physical & ~3u, 4);
    slave->fifo_dispatch += (unsigned)deferred; /* raw_lfb counts no FIFO word while it is set */
    int rc = raw_lfb(slave, remote, n, 1, &data);
    slave->fifo_dispatch -= (unsigned)deferred;
    return rc;
}
/* A register kept as written, by byte lanes. */
static int shadow(uint32_t *slot, unsigned a, unsigned n, int wr, uint32_t *p) {
    unsigned shift = (a & 3) * 8;
    uint32_t lanes = mask(n) << shift;
    if (wr)
        *slot = (*slot & ~lanes) | ((*p << shift) & lanes);
    else
        *p = *slot >> shift & mask(n);
    return PT_VSA_OK;
}
/* Section 19: chroma planes are half resolution on both axes. Pack into YUYV and duplicate chroma vertically.
 */
static int planar_write(PtVsa100 *v, uint32_t address, unsigned n, int wr, uint32_t *word) {
    unsigned plane = (address - 0xc00000) >> 20;
    if (!wr || plane >= 3)
        return pt_vsa100_reject(v, PT_VSA_BAR0, address, wr);
    uint32_t base = v->cmd[0x100 / 4] & 0x3ffffff, stride = v->cmd[0x104 / 4];
    unsigned copies = plane ? 2 : 1, delta = address & 0xfffff;
    uint32_t pos[4][2];
    for (unsigned i = 0; i < n; i++) {
        unsigned off = delta + i, bx = (off & 1023) * (plane ? 4 : 2) + (plane == 2 ? 3 : plane),
                 y = (off >> 10) * copies;
        for (unsigned r = 0; r < copies; r++) {
            uint64_t dest = base + ((stride >> 31) ? tiled(stride & 127, bx, y + r)
                                                   : (uint64_t)(stride & 0x3fff) * (y + r) + bx);
            if (dest >= PT_VSA_RAM)
                return pt_vsa100_reject(v, PT_VSA_BAR0, address, wr);
            pos[i][r] = (uint32_t)dest;
        }
    }
    for (unsigned i = 0; i < n; i++)
        for (unsigned r = 0; r < copies; r++) {
            pt_vsa100_gpu_touch(v, pos[i][r], 1);
            v->ram[pos[i][r]] = (uint8_t)(*word >> (8 * i));
        }
    return PT_VSA_OK;
}
/* A read of BAR0 by which a driver waits on the card: the status (at 0, and its 2D and 3D copies) or a command FIFO's
 * read pointer, depth or hole count. Other registers - the interrupt status a retrace handler reads, say - may be read
 * by another thread while the one writing the FIFO is between a packet's words. */
static int polled(uint32_t a) {
    uint32_t reg = a & ~3u;
    if (reg == 0 || reg == 0x100000 || (reg >= 0x200000 && reg < 0x600000 && (reg & 0x3fc) == 0))
        return 1;
    if (reg < 0x80020 || reg > 0x8007c)
        return 0;
    unsigned index = (reg - 0x80020) % 0x30 / 4;
    return index == 3 || index == 9 || index == 10; /* cmdRdPtrL, cmdFifoDepth, cmdHoleCount */
}
int pt_vsa100_mmio(PtVsa100 *v, unsigned bar, uint32_t a, unsigned n, int wr, uint32_t *p) {
    if (!v || !valid(a, n, p))
        return PT_VSA_REJECT;
    /* The view's granules (pt_vsa100_view_fault): a read needs only what the CPU wrote through them; a BAR1 write
     * closes the granules over its own bytes (raw_lfb); the io and command FIFO registers write no card memory, but
     * lfbMemoryConfig (0x0c) and miscInit1 (0x14) move BAR1's bytes; the 3D registers close them where the card's
     * memory is written - a batch when it draws (pt_vsa100_gpu_flush), a fill, a triangle walked on the CPU
     * (vsa100_3d.c); any other write (2D, planar, the texture port) may write anywhere. Closing every granule on every call made
     * Cinebench ~4 times slower than trapping (u758zzk2c): each command FIFO write paid a protect call per granule. */
    if (!wr && !v->fifo_dispatch && bar == 0 && polled(a))
        v->polls++; /* the guest asked for room or for the end: what it wrote of a packet before, it wrote whole */
    if (!v->fifo_dispatch)
        pt_vsa100_fifo_harvest(v); /* what the CPU wrote into a counted FIFO's lent granules, before anything else */
    uint32_t reg = a & 0xffffcu;
    if (!wr || bar == 1 || (bar == 0 && a >= 0x200000 && a < 0x600000) ||
        ((bar == 2 || (bar == 0 && a < 0x100000)) && reg != 0x0c && reg != 0x14))
        pt_vsa100_view_sync(v);
    else
        pt_vsa100_view_reclaim(v);
    if (wr && (bar == 2 || (bar == 0 && a < 0x80000)) && ((a & 0xfc) == 0x0c || (a & 0xfc) == 0x14))
        pt_vsa100_view_unlend(v); /* lfbMemoryConfig, miscInit1: BAR1's bytes are others */
    if (bar == 2)
        return pt_vsa100_io(v, a, n, wr, p);
    if (!(CFG(4) & 2))
        return PT_VSA_UNMAPPED;
    if (bar == 6) {
        if (!(CFG(0x30) & 1) || a >= 65536)
            return PT_VSA_UNMAPPED;
        if (wr)
            return pt_vsa100_reject(v, PT_VSA_ROM, a, wr);
        uint32_t x = 0;
        for (unsigned i = 0; i < n; i++)
            x |= (uint32_t)(a + i < v->rom_size ? v->rom[a + i] : 255) << (8 * i);
        *p = x;
        return PT_VSA_OK;
    }
    /* The aperture is the PCI window. A command FIFO's packets address the chip's own space, bounded per packet
     * (vsa100_fifo.c): a packet 5 into the texture port reaches the 64 MiB download port at 0x4000000 behind the
     * Voodoo5's 32 MiB BAR0 (Napalm r1.13 13.1.8). */
    if (bar > 1 || (!v->fifo_dispatch && a >= aperture(CFG(0x48) >> (bar ? 4 : 0) & 15)))
        return PT_VSA_UNMAPPED;
    if (bar == 1)
        return raw_lfb(v, a, n, wr, p);
    if (a >= 0xc00000 && a < 0x1000000)
        return planar_write(v, a, n, wr, p);
    if (a < 0x80000)
        return registers(v, a & 255, n, wr, p, 0);
    if (a < 0x100000) {
        unsigned off = a - 0x80000, reg = off & ~3u;
        int rc = pt_vsa100_fifo_reg(v, off, n, wr, p);
        if (rc != PT_VSA_UNMAPPED)
            return rc;
        if (reg <= 0x10 || reg == 0x100 || reg == 0x104)
            return shadow(&v->cmd[reg / 4], off, n, wr, p);
        return pt_vsa100_reject(v, PT_VSA_CMD, off, wr);
    }
    if (a < 0x600000) {
        unsigned base = a < 0x200000 ? 0x100000 : 0x200000, off = a - base, reg = off & ~3u;
        if (base == 0x200000 && (off & 0x3ff) >= 8)
            return pt_vsa100_3d(v, a, n, wr, p);
        int reg_swizzle = base == 0x200000 && (off & (1u << 20)) && n == 4;
        if (base == 0x200000) {
            off &= 0x3ff;
            reg = off & ~3u;
        }
        if (reg == 0) {
            if (wr) {
                v->intr &= ~0x4ac00fc0u;
                return PT_VSA_OK;
            } /* Section 8.1 acknowledgement. */
            *p = status(v) >> ((off & 3) * 8) & mask(n);
            if (reg_swizzle)
                *p = __builtin_bswap32(*p);
            return PT_VSA_OK;
        }
        if (reg == 4) {
            unsigned shift = (off & 3) * 8;
            uint32_t word = wr ? ((reg_swizzle ? __builtin_bswap32(*p) : *p) << shift) : 0;
            int rc = intr_access(v, wr, &word, mask(n) << shift);
            if (!wr)
                *p = (reg_swizzle ? __builtin_bswap32(word) : word) >> shift & mask(n);
            return rc;
        }
        if (base == 0x100000) {
            int rc = pt_vsa100_2d(v, off, n, wr, p);
            return rc ? rc : pt_vsa100_reject(v, PT_VSA_2D, off, wr);
        }
        return pt_vsa100_reject(v, base == 0x100000 ? PT_VSA_2D : PT_VSA_3D, off, wr);
    }
    if (a < 0xa00000 || a >= 0x4000000 || (a >= 0x1000000 && a < 0x2000000))
        return pt_vsa100_3d(v, a, n, wr, p);
    return pt_vsa100_reject(v, PT_VSA_BAR0, a, wr);
}
int pt_vsa100_fifo_download(PtVsa100 *v, uint32_t a, const uint32_t *w, unsigned count) {
    if (!count)
        return PT_VSA_OK;
    pt_vsa100_view_reclaim(v); /* the texture port may write anywhere (pt_vsa100_mmio) */
    if (!(CFG(4) & 2))
        return PT_VSA_UNMAPPED;
    return pt_vsa100_texture_download(v, a, w, count);
}
unsigned pt_vsa100_service(PtVsa100 *v, unsigned budget) {
    pt_vsa100_fifo_harvest(v);
    if (v && pt_vsa100_fifo_busy(v)) /* idle, the service writes nothing */
        pt_vsa100_view_reclaim(v);
    return v ? pt_vsa100_fifo_service(v, budget) : 0;
}
void pt_vsa100_display(const PtVsa100 *v, PtVsaDisplay *d) {
    uint32_t mode = IO(VID);
    *d = (PtVsaDisplay){.start = IO(DESKTOP),
                        .stride = IO(STRIDE) & 32767,
                        .width = IO(SIZE) & 4095,
                        .height = IO(SIZE) >> 12 & 2047,
                        .format = mode >> 18 & 7,
                        .overlay_enabled = (mode >> 8) & 1,
                        .overlay_start = IO(0xfc),
                        .overlay_stride = IO(STRIDE) >> 16 & 0x7fff,
                        .overlay_format = mode >> 21 & 7,
                        .overlay_filter = mode >> 16 & 3,
                        .overlay_tiled = mode >> 25 & 1,
                        .overlay_filter_estimated = (mode & 256) && ((mode >> 16 & 3) == 1 || (mode >> 16 & 3) == 2),
                        .overlay_point_preview = (mode & 256) && (mode >> 16 & 3) == 2 && v->preview_filter4,
                        .tiled = mode >> 24 & 1,
                        .tile_width_bytes = 128,
                        .tile_height = 32,
                        .enabled = (mode & 1) && (mode & (128 | 256)),
                        .clut_bank = mode >> 12 & 1,
                        .clut_bypass = mode >> 10 & 1,
                        .half = mode >> 4 & 1,
                        .cursor_start = IO(0x60),
                        .cursor_color = {IO(0x68), IO(0x6c)},
                        .cursor_on = mode >> 27 & 1,
                        .cursor_x11 = mode >> 1 & 1,
                        .cursor_x = (int)(IO(0x64) & 2047) - 63,
                        .cursor_y = (int)(IO(0x64) >> 16 & 2047) - 63};
}
static unsigned expand5(unsigned x) { return (x << 3) | (x >> 2); }
static unsigned expand6(unsigned x) { return (x << 2) | (x >> 4); }
/* Napalm 11.1.3 and 11.1.15-26. Compare desktop components before CLUT conversion. */
static int overlay_key(uint32_t mode, uint32_t raw, uint32_t low, uint32_t high) {
    unsigned format = mode >> 18 & 7;
    int match = 1;
    if (format == 4 && (mode & 8))
        return ((raw >> 15) & 1) == ((mode >> 6) & 1);
    for (unsigned i = 0, shift = 0; i < (format ? 3u : 1u); i++) {
        unsigned width = format == 1 ? (i == 1 ? 6 : 5) : format == 4 ? 5 : 8, mask = (1u << width) - 1;
        unsigned value = raw >> shift & mask;
        if (value < (low >> shift & mask) || value > (high >> shift & mask))
            match = 0;
        shift += width;
    }
    return match ^ ((mode >> 6) & 1);
}
/* One texel of the overlay surface at sx, sy in its format (RGB565 or 555, 32-bit RGB, YUV 4:2:2); 0 for format 4 or
 * outside the card's memory. */
static int overlay_texel(const PtVsa100 *v, unsigned sx, unsigned sy, uint32_t *rgb) {
    uint32_t mode = IO(VID), fmt = mode >> 21 & 7, stride = IO(STRIDE) >> 16 & 0x7fff;
    if (fmt == 4)
        return 0;
    if (fmt == 5 || fmt == 6) {
        unsigned first = (sx & ~1u) * 2;
        uint32_t pair = 0;
        for (unsigned j = 0; j < 4; j++) {
            unsigned bx = first + j;
            uint64_t addr =
                IO(0xfc) + ((mode & (1u << 25)) ? tiled(stride, bx, sy) : (uint64_t)sy * stride + bx);
            if (addr >= PT_VSA_RAM)
                return 0;
            pair |= (uint32_t)v->ram[addr] << (8 * j);
        }
        *rgb = vsa_yuv_rgb(pair, sx, fmt == 6);
        return 1;
    }
    unsigned n = fmt == 3 ? 4 : 2;
    uint32_t pixel = 0;
    for (unsigned j = 0; j < n; j++) {
        unsigned bx = sx * n + j;
        uint64_t address =
            IO(0xfc) + ((mode & (1u << 25)) ? tiled(stride, bx, sy) : (uint64_t)sy * stride + bx);
        if (address >= PT_VSA_RAM)
            return 0;
        pixel |= (uint32_t)v->ram[address] << (8 * j);
    }
    if (n == 2) {
        unsigned g = (fmt == 1 || fmt == 7) ? 6 : 5;
        unsigned red = expand5((pixel >> (5 + g)) & 31),
                 green = g == 6 ? expand6((pixel >> 5) & 63) : expand5((pixel >> 5) & 31);
        pixel = red << 16 | green << 8 | expand5(pixel & 31);
    }
    *rgb = pixel & 0xffffff;
    return 1;
}
/* Invert the ordered quantizer at the centre of its bin. 3dfx documents the filter
 * topology and threshold, but not this reconstruction rounding. Advertised by the descriptor. */
static unsigned box_component(unsigned expanded, unsigned bits, unsigned phase) {
    if (expanded == 0 || expanded == 255)
        return expanded;
    unsigned code = expanded >> (8 - bits), max = (1u << bits) - 1;
    int eighths = (int)(8 * code + 4) - (int)(phase * 2);
    int value = (eighths * 255 + (int)max * 4) / (int)(max * 8);
    return (unsigned)(value < 0 ? 0 : value > 255 ? 255 : value);
}
/* Section 11.1.2: reject each neighbor component outside the center's delta.
 * When every possible tap becomes the center, the unpublished weights cannot affect the result.
 * Consider the union of four adjacent horizontal taps containing the center. */
static int horizontal_consensus(const PtVsa100 *v, unsigned sx, unsigned sy, unsigned xmax, uint32_t center) {
    unsigned fmt = IO(VID) >> 21 & 7;
    unsigned first = sx > 3 ? sx - 3 : 0, last = sx + 3 < xmax ? sx + 3 : xmax;
    for (unsigned x = first; x <= last; x++) {
        uint32_t q;
        if (!overlay_texel(v, x, sy, &q))
            return 0;
        for (unsigned shift = 0; shift <= 16; shift += 8) {
            unsigned a = center >> shift & 255, b = q >> shift & 255;
            if ((fmt == 0 || fmt == 7) && ((a != 0 && a != 255) || (b != 0 && b != 255)))
                return 0;
            unsigned limit = IO(0x58) >> shift & 63;
            if (a != b && (!limit || (a > b ? a - b : b - a) <= limit))
                return 0;
        }
    }
    return 1;
}
/* The overlay over one desktop pixel: inside its window, and where the chroma key lets it through, the scaled and
 * filtered overlay's colour replaces rgb (or is added to it). 0: an overlay mode not modelled here (capture, stereo,
 * interlaced fields, a scaled overlay over line-interleaved memory). */
static int overlay(const PtVsa100 *v, unsigned x, unsigned physical_y, unsigned screen_y,
                   uint32_t desktop_raw, unsigned rgb[3]) {
    uint32_t mode = IO(VID), start = IO(0x9c), end = IO(0xa0);
    unsigned x0 = start & 4095, y0 = start >> 12 & 4095, x1 = end & 4095, y1 = end >> 12 & 4095;
    if (!(mode & 256) || x < x0 || x > x1 || screen_y < y0 || screen_y > y1)
        return 1;
    unsigned sum = (CFG(0x80) >> 3) & 1;
    if (!sum && (mode & 128) && (mode & 32) && !overlay_key(mode, desktop_raw, IO(0x8c), IO(0x90)))
        return 1;
    if (mode & ((1u << 9) | 4u | (1u << 31)))
        return 0; /* Capture, alternating eyes or interlaced fields. */
    unsigned filter = (mode >> 16) & 3;
    if ((mode & (1u << 26)) && filter == 3)
        filter = 0; /* Section 11.3: bilinear magnification becomes point sampling in dual-pixel mode. */
    unsigned dx = (mode & (1u << 14)) ? IO(0xa4) & 0xfffff : 1u << 20;
    unsigned dy = (mode & (1u << 15)) ? IO(0xac) & 0xfffff : 1u << 20;
    uint64_t u = (uint64_t)(x - x0) * dx + ((IO(0xa8) & 0x7ffffu) << 1);
    uint64_t t = (uint64_t)(screen_y - y0) * dy + ((IO(0xe0) & 0x7ffffu) << 1);
    uint64_t ymax = (uint64_t)(y1 - y0) * dy + ((IO(0xe0) & 0x7ffffu) << 1);
    uint64_t xmax = (uint64_t)(x1 - x0) * dx + ((IO(0xa8) & 0x7ffffu) << 1);
    unsigned sx = (unsigned)(u >> 20), sy = (unsigned)(t >> 20), xx = sx, yy = sy;
    unsigned logical_y = sy;
    if (physical_y != screen_y) {
        /* With line-interleaving, the two local memories contain packed scanlines. */
        if (y0 || dy != (1u << 20) || (IO(0xe0) & 0x7ffff) || (filter && filter != 2))
            return 0;
        sy = yy = physical_y;
    }
    if ((filter == 1 || filter == 2) && (sx == (unsigned)(xmax >> 20) || logical_y == (unsigned)(ymax >> 20)))
        filter = 0;
    if (filter == 3 || filter == 1) {
        xx += sx < (unsigned)(xmax >> 20);
        yy += sy < (unsigned)(ymax >> 20);
    }
    uint32_t sample[4];
    if (!overlay_texel(v, sx, sy, &sample[0]))
        return 0;
    if (filter == 2 && !v->preview_filter4 && !horizontal_consensus(v, sx, sy, (unsigned)(xmax >> 20), sample[0]))
        return 0;
    if (filter == 3 || filter == 1) {
        if (!overlay_texel(v, xx, sy, &sample[1]) || !overlay_texel(v, sx, yy, &sample[2]) ||
            !overlay_texel(v, xx, yy, &sample[3]))
            return 0;
    }
    unsigned fx = (unsigned)u & 0xfffff, fy = (unsigned)t & 0xfffff;
    for (unsigned i = 0; i < 3; i++) {
        unsigned shift = 16 - 8 * i, c = sample[0] >> shift & 255;
        if (filter == 3) {
            uint64_t top = (uint64_t)c * ((1u << 20) - fx) + (uint64_t)(sample[1] >> shift & 255) * fx;
            uint64_t bot = (uint64_t)(sample[2] >> shift & 255) * ((1u << 20) - fx) +
                           (uint64_t)(sample[3] >> shift & 255) * fx;
            c = (unsigned)((top * ((1u << 20) - fy) + bot * fy) >> 40);
        }
        if (filter == 1) {
            unsigned fmt = mode >> 21 & 7, total = 0, limit = (IO(0x58) >> shift) & 63;
            static const unsigned phase[4] = {0, 2, 3, 1};
            unsigned px = sx + (start >> 24 & 3), py = sy + (start >> 26 & 3);
            unsigned bits = i == 1 && fmt == 7 ? 6 : 5;
            unsigned center =
                (fmt == 7 || fmt == 0) ? box_component(c, bits, phase[((py & 1) << 1) | (px & 1)]) : c;
            for (unsigned k = 0; k < 4; k++) {
                unsigned q = sample[k] >> shift & 255;
                if (fmt == 7 || fmt == 0)
                    q = box_component(q, bits, phase[(((py + (k >> 1)) & 1) << 1) | ((px + k) & 1)]);
                total += (q > center ? q - center : center - q) > limit ? center : q;
            }
            c = (total + 2) / 4;
        }
        if (!(mode & (1u << 11)))
            c = v->palette[((mode >> 13 & 1) * 256) + c] >> shift & 255;
        rgb[i] = c + (sum ? rgb[i] : 0);
    }
    return 1;
}
/* The overlay inside its window as the games show it, row by row: RGB texels, point sampled or through the 2x2 box
 * filter of a dithered 16-bit buffer (vidProcCfg filter 1 - Unreal Tournament through Glide: 640x480 texels, 565,
 * tiled, CLUT, no desktop; u758zzj4). overlay() pays four texels of two bytes each, fifteen divisions for the
 * dither's centres and its address arithmetic for every pixel, up to 60 frames a second on the vCPU's thread - with
 * the hash and the copy 30 % of that thread in a level of UT (u758zzk8). Here a row of texels is decoded once and
 * serves the row below it too, and the centres come from a table. The same picture as overlay(), pixel for pixel:
 * what is not handled (the chroma key, bilinear and the four-tap filter, capture, stereo, interlace, a texel that
 * overlay_texel refuses) is left to it. */
typedef struct {
    uint32_t mode, limit, bank, dx, dy, u0, t0;
    unsigned x0, y0, xmax, ymax, filter, sum, dither, six, px, py; /* six: the overlay's green has 6 bits */
    unsigned sy, top, have[2], at[2];
    uint8_t centre[2][4][256];
    uint32_t line[2][4098];
} OverlayRows;
/* The two overlay source rows a screen row samples, scaled, for overlay_pixel; 0 when the overlay is off or not drawn
 * this way (keyed, 4-tap filter without preview). */
static int overlay_rows(const PtVsa100 *v, OverlayRows *o) {
    uint32_t mode = IO(VID), start = IO(0x9c), end = IO(0xa0);
    unsigned fmt = mode >> 21 & 7, filter = mode >> 16 & 3, sum = (CFG(0x80) >> 3) & 1;
    if (!(mode & 256) || (mode & ((1u << 9) | 4u | (1u << 31))) || filter == 3 ||
        (filter == 2 && !v->preview_filter4) || (!sum && (mode & 128) && (mode & 32)))
        return 0;
    o->mode = mode, o->filter = filter, o->sum = sum, o->limit = IO(0x58), o->bank = (mode >> 13 & 1) * 256;
    o->dx = (mode & (1u << 14)) ? IO(0xa4) & 0xfffff : 1u << 20;
    o->dy = (mode & (1u << 15)) ? IO(0xac) & 0xfffff : 1u << 20;
    o->u0 = (IO(0xa8) & 0x7ffffu) << 1, o->t0 = (IO(0xe0) & 0x7ffffu) << 1;
    o->x0 = start & 4095, o->y0 = start >> 12 & 4095;
    o->xmax = (unsigned)(((uint64_t)((end & 4095) - o->x0) * o->dx + o->u0) >> 20);
    o->ymax = (unsigned)(((uint64_t)((end >> 12 & 4095) - o->y0) * o->dy + o->t0) >> 20);
    o->dither = fmt == 7 || fmt == 0, o->six = fmt == 7, o->px = start >> 24 & 3, o->py = start >> 26 & 3;
    o->have[0] = o->have[1] = 0;
    for (unsigned bits = 5; filter == 1 && o->dither && bits <= 6; bits++)
        for (unsigned phase = 0; phase < 4; phase++)
            for (unsigned c = 0; c < 256; c++)
                o->centre[bits - 5][phase][c] = (uint8_t)box_component(c, bits, phase);
    return o->xmax <= 4096;
}
/* The texel rows of screen row y, decoded. 0: one of the texels is not in the memory (overlay() says where). */
static int overlay_row(const PtVsa100 *v, OverlayRows *o, unsigned y) {
    o->sy = (unsigned)(((uint64_t)(y - o->y0) * o->dy + o->t0) >> 20);
    unsigned rows = o->filter == 1 && o->sy != o->ymax ? 2 : 1, first = o->u0 >> 20;
    for (unsigned r = 0; r < rows; r++) {
        unsigned sy = o->sy + r, slot = o->have[0] && o->at[0] == sy ? 0 : o->have[1] && o->at[1] == sy ? 1 : 2;
        if (slot == 2) { /* not decoded yet */
            slot = r ? !o->top : 0;
            o->have[slot] = 0;
            /* A linear row of 16-bit texels at once: overlay_texel's address arithmetic per byte was half the
             * picture's time for a 1024x768 565 overlay. */
            unsigned fmt = o->mode >> 21 & 7, stride = IO(STRIDE) >> 16 & 0x7fff, tile = !!(o->mode & (1u << 25));
            unsigned g = (fmt == 1 || fmt == 7) ? 6 : 5, sx = first;
            /* runs of texels contiguous in the memory: the row, or what of it one tile holds (128 bytes) */
            while ((fmt <= 2 || fmt == 7) && sx <= o->xmax) {
                unsigned bx = 2 * sx, run = tile ? (128 - bx % 128) / 2 : o->xmax - sx + 1;
                run = run < o->xmax - sx + 1 ? run : o->xmax - sx + 1;
                uint64_t at = IO(0xfc) + (tile ? tiled(stride, bx, sy) : (uint64_t)sy * stride + bx);
                if (at + 2ull * run > PT_VSA_RAM)
                    break;
                const uint8_t *q = v->ram + at;
                for (unsigned i = 0; i < run; i++, sx++, q += 2) {
                    unsigned pixel = q[0] | (unsigned)q[1] << 8;
                    unsigned red = expand5((pixel >> (5 + g)) & 31),
                             green = g == 6 ? expand6((pixel >> 5) & 63) : expand5((pixel >> 5) & 31);
                    o->line[slot][sx] = red << 16 | green << 8 | expand5(pixel & 31);
                }
            }
            if (sx <= o->xmax)
                for (sx = first; sx <= o->xmax; sx++)
                    if (!overlay_texel(v, sx, sy, &o->line[slot][sx]))
                        return 0;
            o->have[slot] = 1, o->at[slot] = sy;
        }
        if (!r)
            o->top = slot;
    }
    return 1;
}
/* One overlay pixel from overlay_rows: point or 2x2 box filtered, dithered as the card's filter does. */
static void overlay_pixel(const PtVsa100 *v, const OverlayRows *o, unsigned x, unsigned rgb[3]) {
    static const unsigned phase[4] = {0, 2, 3, 1};
    unsigned sx = (unsigned)(((uint64_t)(x - o->x0) * o->dx + o->u0) >> 20);
    int box = o->filter == 1 && sx != o->xmax && o->sy != o->ymax;
    const uint32_t *top = o->line[o->top], *bottom = o->line[!o->top];
    uint32_t sample[4] = {top[sx], box ? top[sx + 1] : 0, box ? bottom[sx] : 0, box ? bottom[sx + 1] : 0};
    unsigned px = sx + o->px, py = o->sy + o->py;
    for (unsigned i = 0; i < 3; i++) {
        unsigned shift = 16 - 8 * i, c = sample[0] >> shift & 255;
        if (box) {
            const uint8_t(*centre)[256] = o->centre[i == 1 && o->six];
            unsigned total = 0, limit = o->limit >> shift & 63;
            unsigned middle = o->dither ? centre[phase[((py & 1) << 1) | (px & 1)]][c] : c;
            for (unsigned k = 0; k < 4; k++) {
                unsigned q = sample[k] >> shift & 255;
                if (o->dither)
                    q = centre[phase[(((py + (k >> 1)) & 1) << 1) | ((px + k) & 1)]][q];
                total += (q > middle ? q - middle : middle - q) > limit ? middle : q;
            }
            c = (total + 2) / 4;
        }
        if (!(o->mode & (1u << 11)))
            c = v->palette[o->bank + c] >> shift & 255;
        rgb[i] = c + (o->sum ? rgb[i] : 0);
    }
}
/* The CPU owner keeps the display registers stable until it publishes the frame. */
/* A desktop pixel's bytes (little-endian) to RGB: CLUT, or the 16-bit expansions and the CLUT per component. */
static void desktop_rgb(const PtVsa100 *v, const PtVsaDisplay *d, uint32_t pix, unsigned rgb[3]) {
    uint32_t bank = 256 * d->clut_bank;
    if (!d->format)
        pix = d->clut_bypass ? pix * 0x10101 : v->palette[bank + pix];
    else {
        if (d->format == 1)
            pix = expand5(pix >> 11) << 16 | expand6(pix >> 5 & 63) << 8 | expand5(pix & 31);
        if (d->format == 4)
            pix = expand5(pix >> 10 & 31) << 16 | expand5(pix >> 5 & 31) << 8 | expand5(pix & 31);
        if (!d->clut_bypass)
            pix = (v->palette[bank + (pix >> 16 & 255)] & 0xff0000) |
                  (v->palette[bank + (pix >> 8 & 255)] & 0xff00) | (v->palette[bank + (pix & 255)] & 255);
    }
    rgb[0] = pix >> 16 & 255;
    rgb[1] = pix >> 8 & 255;
    rgb[2] = pix & 255;
}
/* The displayed pixel at x on a scan line of display d, desktop and overlay; 0 outside the picture or where overlay()
 * gives up. */
static int sample_at(const PtVsa100 *v, const PtVsaDisplay *d, unsigned x, unsigned physical_y, unsigned screen_y, unsigned rgb[3]) {
    static const unsigned sizes[] = {1, 2, 3, 4, 2};
    if (!rgb || !d->enabled || x >= d->width || screen_y >= d->height || physical_y >= d->height)
        return 0;
    if (!(IO(VID) & 128)) {
        rgb[0] = rgb[1] = rgb[2] = 0;
        return overlay(v, x, physical_y, screen_y, 0, rgb);
    }
    if (d->format >= 5)
        return 0;
    unsigned bytes = sizes[d->format], row = d->half ? physical_y / 2 : physical_y;
    uint32_t pix = 0;
    for (unsigned i = 0; i < bytes; i++) {
        unsigned bx = x * bytes + i;
        uint64_t pos = d->start + (d->tiled ? tiled(d->stride, bx, row) : (uint64_t)d->stride * row + bx);
        if (pos >= PT_VSA_RAM)
            return 0;
        pix |= (uint32_t)v->ram[pos] << (8 * i);
    }
    desktop_rgb(v, d, pix, rgb);
    return overlay(v, x, physical_y, screen_y, pix, rgb);
}
int pt_vsa100_sample(const PtVsa100 *v, unsigned x, unsigned physical_y, unsigned screen_y, unsigned rgb[3]) {
    PtVsaDisplay d;
    pt_vsa100_display(v, &d);
    return sample_at(v, &d, x, physical_y, screen_y, rgb);
}

/* The hardware cursor (64 x 64, two bit planes; Windows style with inversion, or X11 style) drawn over rgb at x, y of
 * display d. 0 only when its pattern is not in the card's memory. */
static int cursor_at(const PtVsa100 *v, const PtVsaDisplay *d, unsigned x, unsigned y, unsigned rgb[3]) {
    if (!d->cursor_on)
        return 1;
    if (d->cursor_start > PT_VSA_RAM - 1024)
        return 0;
    unsigned cx = x - d->cursor_x, cy = y - d->cursor_y;
    if (cx >= 64 || cy >= 64)
        return 1;
    unsigned pos = d->cursor_start + cy * 16 + cx / 8, bit = 7 - cx % 8;
    unsigned a = v->ram[pos] >> bit & 1, b = v->ram[pos + 8] >> bit & 1;
    if (d->cursor_x11 ? a : !a) {
        for (unsigned i = 0; i < 3; i++)
            rgb[i] = (d->cursor_color[b] >> (16 - 8 * i)) & 255;
    } else if (!d->cursor_x11 && b) {
        for (unsigned i = 0; i < 3; i++)
            rgb[i] ^= 255;
    }
    return 1;
}
int pt_vsa100_cursor(const PtVsa100 *v, unsigned x, unsigned y, unsigned rgb[3]) {
    PtVsaDisplay d;
    pt_vsa100_display(v, &d);
    return cursor_at(v, &d, x, y, rgb);
}
int pt_vsa100_sample_in(const PtVsa100 *v, const PtVsaDisplay *d, unsigned x, unsigned physical_y, unsigned screen_y,
                        unsigned rgb[3]) {
    return sample_at(v, d, x, physical_y, screen_y, rgb);
}
int pt_vsa100_cursor_in(const PtVsa100 *v, const PtVsaDisplay *d, unsigned x, unsigned y, unsigned rgb[3]) {
    return cursor_at(v, d, x, y, rgb);
}
struct PtVsaLines {
    OverlayRows rows;
    int by_rows;
    unsigned rgb[4096][3];
};
PtVsaLines *pt_vsa100_lines(PtVsaLines *l, const PtVsa100 *v) {
    if (!l && !(l = malloc(sizeof *l)))
        return NULL;
    l->by_rows = overlay_rows(v, &l->rows);
    return l;
}
/* pt_vsa100_rgba's row loop for one chip's line of an SLI picture: the desktop row by row where it is linear, the
 * overlay's texels decoded once a row (pair_rgba paid overlay() for each pixel). On a line of the other memory
 * (physical_y apart from screen_y) the overlay is unscaled from row 0, as overlay() requires, and its row is the
 * physical one. */
const PtVsaRgb *pt_vsa100_line(const PtVsa100 *v, const PtVsaDisplay *d, PtVsaLines *l, unsigned physical_y,
                               unsigned screen_y) {
    static const unsigned sizes[] = {1, 2, 3, 4, 2};
    if (!l || !d->enabled || d->width > 4096 || physical_y >= d->height || screen_y >= d->height)
        return NULL;
    uint32_t mode = IO(VID), ox = IO(0x9c), oend = IO(0xa0);
    unsigned ox0 = ox & 4095, oy0 = ox >> 12 & 4095, ox1 = oend & 4095, oy1 = oend >> 12 & 4095;
    unsigned nb = (mode & 128) && d->format < 5 && !d->tiled ? sizes[d->format] : 0;
    int by_rows = l->by_rows && (physical_y == screen_y ||
                                 (!l->rows.y0 && l->rows.dy == 1u << 20 && !l->rows.t0 && l->rows.filter != 1));
    uint64_t base = d->start + (uint64_t)d->stride * (d->half ? physical_y / 2 : physical_y);
    int fast = nb && base + (uint64_t)d->width * nb <= PT_VSA_RAM;
    int window = (mode & 256) && screen_y >= oy0 && screen_y <= oy1;
    int texels = window && by_rows && (fast || !(mode & 128)) && overlay_row(v, &l->rows, physical_y);
    for (unsigned x = 0; x < d->width; x++) {
        unsigned *rgb = l->rgb[x];
        int inside = window && x >= ox0 && x <= ox1;
        rgb[0] = rgb[1] = rgb[2] = 0;
        if (fast && (!inside || texels)) {
            const uint8_t *q = v->ram + base + (uint64_t)x * nb;
            uint32_t pix = q[0];
            for (unsigned i = 1; i < nb; i++)
                pix |= (uint32_t)q[i] << (8 * i);
            desktop_rgb(v, d, pix, rgb);
        } else if (!(inside && texels) && !sample_at(v, d, x, physical_y, screen_y, rgb))
            return NULL;
        if (inside && texels)
            overlay_pixel(v, &l->rows, x, rgb);
    }
    return (const PtVsaRgb *)l->rgb;
}

/* Eight bytes at a time (a 64-bit multiply and fold per word): a 1024x768 16-bit frame in about a tenth of a
 * millisecond, where its conversion took milliseconds on the main loop with the vCPU waiting. */
static uint64_t mix(uint64_t h, uint64_t w) {
    h = (h ^ w) * 0x9e3779b97f4a7c15u;
    return h ^ (h >> 29);
}
static uint64_t hash_bytes(uint64_t h, const uint8_t *p, uint64_t start, uint64_t n) {
    if (start >= PT_VSA_RAM)
        return mix(h, start);
    if (n > PT_VSA_RAM - start)
        n = PT_VSA_RAM - start;
    h = mix(h, start ^ n << 32);
    uint64_t i = 0, w;
    for (; i + 8 <= n; i += 8) {
        memcpy(&w, p + start + i, 8);
        h = mix(h, w);
    }
    for (w = 0; i < n; i++)
        w = w << 8 | p[start + i];
    return mix(h, w);
}
/* The bytes of the card's memory the picture reads: the cursor's pattern, the desktop, the overlay's rows to the last
 * one its window samples (as the clock touches them). */
/* The lines of `rows` screen lines a chip's video fetches from its memory: all of them, or in SLI those cfgSliLfbCtrl's
 * fetch mask gives it (pt_vsa100_pair_rgba's matches): its memory holds its own lines, one after the other. */
static unsigned fetched_lines(const PtVsa100 *v, unsigned rows) {
    uint32_t sli = CFG(0x80), mask = CFG(0x84);
    if (!(sli & 1))
        return rows;
    unsigned lines = 0;
    for (unsigned y = 0; y < rows; y++)
        lines += ((y & (mask & 255)) == ((mask >> 8) & 255)) ^ ((sli >> 8) & 1);
    return lines;
}
static unsigned shown_spans(const PtVsa100 *v, uint32_t at[3], uint32_t n[3]) {
    uint32_t mode = IO(VID);
    unsigned k = 0, rows = IO(SIZE) >> 12 & 2047;
    if (mode & (1u << 27))
        at[k] = IO(0x60), n[k++] = 1024;
    if (mode & 128)
        at[k] = IO(DESKTOP), n[k++] = shown(IO(STRIDE) & 32767, fetched_lines(v, rows), mode >> 24 & 1);
    if (mode & 256) {
        uint32_t from = IO(0x9c), to = IO(0xa0), dy = (mode & (1u << 15)) ? IO(0xac) & 0xfffff : 1u << 20;
        uint64_t last = (uint64_t)((to >> 12 & 4095) - (from >> 12 & 4095)) * dy + ((IO(0xe0) & 0x7ffffu) << 1);
        /* rows 0 to the last the window samples (overlay_row reads the row below only short of it): one more held
         * a tile row of the next buffer of a triple buffer, the one being drawn, and every picture waited for it */
        /* in SLI the chip's own lines of them: the screen's 768 rows over the 384 of a chip's buffer reached into
         * the next buffer, the one being drawn - every picture waited for its batches, and with no waits the
         * picture stood while they drew */
        at[k] = IO(0xfc), n[k++] = shown(IO(STRIDE) >> 16 & 0x7fff, fetched_lines(v, (last >> 20) + 1), mode >> 25 & 1);
    }
    return k;
}
void pt_vsa100_touch_shown(PtVsa100 *v) {
    pt_vsa100_touch_shown_as(v, v);
}
void pt_vsa100_touch_shown_as(PtVsa100 *v, const PtVsa100 *regs) {
    uint32_t at[3], n[3];
    for (unsigned k = 0, spans = shown_spans(regs, at, n); k < spans; k++)
        if (at[k] < PT_VSA_RAM)
            pt_vsa100_gpu_touch(v, at[k], n[k] < PT_VSA_RAM - at[k] ? n[k] : PT_VSA_RAM - at[k]);
}
unsigned pt_vsa100_shown_keep_as(PtVsa100 *v, const PtVsa100 *regs) {
    uint32_t at[3], n[3];
    unsigned keep = UINT32_MAX;
    for (unsigned k = 0, spans = shown_spans(regs, at, n); k < spans; k++)
        if (at[k] < PT_VSA_RAM) {
            unsigned c = pt_vsa100_gpu_touch_keep(v, at[k], n[k] < PT_VSA_RAM - at[k] ? n[k] : PT_VSA_RAM - at[k]);
            keep = c < keep ? c : keep;
        }
    return keep;
}
int pt_vsa100_shown_busy_as(PtVsa100 *v, const PtVsa100 *regs) {
    uint32_t at[3], n[3];
    int busy = 0;
    for (unsigned k = 0, spans = shown_spans(regs, at, n); k < spans; k++) /* each: an open batch over it started */
        if (at[k] < PT_VSA_RAM)
            busy |= pt_vsa100_gpu_touch_busy(v, at[k], n[k] < PT_VSA_RAM - at[k] ? n[k] : PT_VSA_RAM - at[k]);
    return busy;
}
uint64_t pt_vsa100_shown_hash(const PtVsa100 *v) {
    uint64_t h = 0x243f6a8885a308d3u;
    for (unsigned a = 0x58; a < 0x100; a += 4)
        if (a != LINE)
            h = mix(h, (uint64_t)IO(a) << 8 | a);
    h = mix(h, CFG(0x80));
    h = mix(h, (uint64_t)v->preview_filter4 << 32 | v->vgamisc);
    for (unsigned i = 0; i < 512; i += 2)
        h = mix(h, (uint64_t)v->palette[i] << 32 | v->palette[i + 1]);
    uint32_t at[3], n[3];
    for (unsigned k = 0, spans = shown_spans(v, at, n); k < spans; k++)
        h = hash_bytes(h, v->ram, at[k], n[k]);
    return h;
}
int pt_vsa100_rgba(const PtVsa100 *v, uint8_t *dst, size_t bytes, size_t pitch) {
    PtVsaDisplay d;
    pt_vsa100_display(v, &d);
    if (!dst || !d.enabled || !d.width || !d.height || pitch < 4 * d.width || bytes < 4 * d.width ||
        (d.height > 1 && pitch > (bytes - 4 * d.width) / (d.height - 1)))
        return 0;
    unsigned divider = (CFG(0x80) >> 12) & 7;
    if (divider > 5)
        return 0;
    /* A linear desktop's pixels outside the overlay's window are read row by row here (sample_at would do the same
     * one pixel at a time: in Cinebench on the V5 sample_at, overlay and this loop were ~28 % of the vCPU thread, every
     * changed frame up to 60 times a second; u758zzm7). The rest - tiles, a blanked desktop, the overlay - as before. */
    static const unsigned sizes[] = {1, 2, 3, 4, 2};
    uint32_t mode = IO(VID), ox = IO(0x9c), oend = IO(0xa0);
    unsigned ox0 = ox & 4095, oy0 = ox >> 12 & 4095, ox1 = oend & 4095, oy1 = oend >> 12 & 4095;
    unsigned nb = (mode & 128) && d.format < 5 && !d.tiled ? sizes[d.format] : 0;
    OverlayRows rows;
    int by_rows = overlay_rows(v, &rows);
    for (unsigned y = 0; y < d.height; y++) {
        uint64_t base = d.start + (uint64_t)d.stride * (d.half ? y / 2 : y);
        int fast = nb && base + (uint64_t)d.width * nb <= PT_VSA_RAM, window = (mode & 256) && y >= oy0 && y <= oy1;
        int texels = window && by_rows && (fast || !(mode & 128)) && overlay_row(v, &rows, y);
        for (unsigned x = 0; x < d.width; x++) {
            unsigned rgb[3] = {0, 0, 0};
            int inside = window && x >= ox0 && x <= ox1;
            if (fast && (!inside || texels)) {
                const uint8_t *q = v->ram + base + (uint64_t)x * nb;
                uint32_t pix = q[0];
                for (unsigned i = 1; i < nb; i++)
                    pix |= (uint32_t)q[i] << (8 * i);
                desktop_rgb(v, &d, pix, rgb);
            } else if (!(inside && texels) && !sample_at(v, &d, x, y, y, rgb))
                return 0;
            if (inside && texels)
                overlay_pixel(v, &rows, x, rgb);
            for (unsigned i = 0; i < 3; i++) {
                rgb[i] >>= divider;
                if (rgb[i] > 255)
                    rgb[i] = 255;
            }
            if (!cursor_at(v, &d, x, y, rgb))
                return 0;
            uint8_t *q = dst + y * pitch + 4 * x;
            q[0] = rgb[0];
            q[1] = rgb[1];
            q[2] = rgb[2];
            q[3] = 255;
        }
    }
    return 1;
}
