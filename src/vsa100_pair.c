/* SPDX-License-Identifier: GPL-2.0-or-later */
/* 3dfx Napalm r1.13, sections 16.24-30, 21.7 and 23. Two functions in one PCI slot. */
#include "pt_vsa100_pair.h"
#include "pt_vsa100_gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int pair_mmio(PtVsa100Pair *, unsigned fn, unsigned bar, uint32_t a, unsigned n, int wr, uint32_t *value);

int pt_vsa100_pair_attach(PtVsa100Pair *p, PtVsa100 *master, PtVsa100 *slave) {
    if (!p || !master || !slave || !master->ram || !slave->ram)
        return 0;
    uintptr_t m = (uintptr_t)master->ram, s = (uintptr_t)slave->ram;
    if ((m < s ? s - m : m - s) < PT_VSA_RAM)
        return 0;
    *p = (PtVsa100Pair){.chip = {master, slave}, .mirror_fifos = 1, .run_by_one = 1};
    master->raster.chip_id = 0;
    slave->raster.chip_id = 1;
    master->strap1 |= 1u << 19;
    slave->strap1 |= (1u << 10) | (1u << 15) | (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21);
    master->pci[0x40 / 4] |= 1u << 28;
    slave->pci[0x40 / 4] |= 1u << 28;
    slave->pci[8 / 4] = 0x04000000 | (slave->pci[8 / 4] & 255);
    slave->io[0x28 / 4] |= 1u << 1;
    return 1;
}
int pt_vsa100_pair_config(PtVsa100Pair *p, unsigned fn, unsigned off, unsigned n, int wr, uint32_t *val) {
    if (!p || fn > 1)
        return PT_VSA_UNMAPPED;
    if (!val || !(n == 1 || n == 2 || n == 4) || (off & (n - 1)))
        return PT_VSA_REJECT;
    /* The slave's configuration decides which of function 0's writes it snoops (snooped()): a granule of the master's
     * lent to the CPU before would keep taking the writes alone. A driver may turn SLI on with Glide's FIFO already
     * lent; the slave then ran a stale ring and faulted. */
    if (fn && wr) {
        if (p->chip[0]->fifo_mirror)
            pt_vsa100_fifo_harvest(p->chip[0]); /* its words to the slave while it is still the mirror */
        pt_vsa100_view_reclaim(p->chip[0]);
        pt_vsa100_view_unlend(p->chip[0]);
        p->chip[0]->fifo_mirror = NULL;
    }
    if (fn && !p->chip[fn]->rom_size && (off & ~3u) == 0x30) {
        if (!wr)
            *val = 0;
        return PT_VSA_OK;
    }
    return pt_vsa100_config(p->chip[fn], off, n, wr, val);
}
static unsigned aperture_mask(unsigned field) {
    static const unsigned megs[] = {128, 256, 512, 1024, 64, 32, 16, 8, 4};
    return field < 9 ? ((megs[field] << 20) - 1) : 0;
}
static int snooped(const PtVsa100Pair *p, unsigned bar, uint32_t a, unsigned *remote) {
    const PtVsa100 *m = p->chip[0], *s = p->chip[1];
    unsigned init = s->pci[0x40 / 4], decode = s->pci[0x48 / 4];
    if (bar > 1 || !(m->pci[4 / 4] & 2) || !(s->pci[4 / 4] & 2) || !(m->pci[0x40 / 4] & (1u << 11)) ||
        !(init & (1u << 11)) || !(init & (1u << 14)) || !(init & (1u << (12 + bar))))
        return 0;
    unsigned cm = aperture_mask((m->pci[0x48 / 4] >> (bar * 4)) & 15);
    unsigned mask = aperture_mask((decode >> (10 + bar * 4)) & 15);
    if (!cm || !mask || a > cm)
        return 0;
    uint32_t src = (m->pci[4 + bar] & ~cm) + a;
    uint32_t match = (bar ? decode >> 18 : init >> 15) & 1023;
    if ((src & ~mask) != ((match << 22) & ~mask))
        return 0;
    *remote = src & mask;
    return 1;
}
/* An address of function 0's BAR past what the master decodes (cfgPciDecode), inside the slave's own BAR: the slave's.
 * A driver may place a hidden slave there itself - its BARs are the master's resources plus the master's decode per
 * chip - so one window of the board covers both chips; past its decode the master does not answer. With the slave's
 * memory off, or its BAR elsewhere, the master answers as before (unmapped there). */
static int slave_owns(const PtVsa100Pair *p, unsigned bar, uint32_t a, uint32_t *remote) {
    const PtVsa100 *m = p->chip[0], *s = p->chip[1];
    if (bar > 1 || !(s->pci[4 / 4] & 2))
        return 0;
    unsigned cm = aperture_mask((m->pci[0x48 / 4] >> (bar * 4)) & 15);
    unsigned sm = aperture_mask((s->pci[0x48 / 4] >> (bar * 4)) & 15);
    if (!cm || !sm || a <= cm)
        return 0;
    uint32_t at = (m->pci[4 + bar] & ~15u) + a, base = s->pci[4 + bar] & ~15u;
    if (at < base || at - base > sm)
        return 0;
    *remote = at - base;
    return 1;
}
/* The fast linear frame buffer of function 0 (pt_vsa100_view_fault). A write that the other chip takes as well is
 * not memory of this one alone: it traps, as before; so does the slave's part of the window. */
int pt_vsa100_pair_view_fault(PtVsa100Pair *p, uint32_t offset, int write) {
    unsigned remote;
    uint32_t theirs;
    if (!p || slave_owns(p, 1, offset, &theirs))
        return 0;
    PtVsa100 *m = p->chip[0], *s = p->chip[1];
    if (write && snooped(p, 1, offset, &remote)) {
        /* Except a counted command FIFO's granule when the slave has the same FIFO at the same place: lent, its
         * words counted on both chips by the master's harvest (PtVsa100.fifo_mirror). Trapped, every command word in
         * SLI was an exit. */
        if (!p->mirror_fifos || remote != offset || !pt_vsa100_fifo_mirrors(m, s))
            return 0;
        if (m->fifo_mirror != s) { /* granules lent before without one: back first */
            pt_vsa100_view_unlend(m);
            m->fifo_mirror = s;
        }
        return pt_vsa100_view_fault(m, offset, write);
    }
    if (write && m->fifo_mirror) { /* the slave snoops no more: its words no longer go with the master's */
        pt_vsa100_view_unlend(m);
        m->fifo_mirror = NULL;
    }
    return pt_vsa100_view_fault(m, offset, write);
}
int pt_vsa100_pair_mmio(PtVsa100Pair *p, unsigned fn, unsigned bar, uint32_t a, unsigned n, int wr,
                        uint32_t *value) {
    int rc = pair_mmio(p, fn, bar, a, n, wr, value);
    /* The card runs what software bumps (cmdBump0/1) as it comes: here now, not at the board's next service. Mac OS
     * 9's 3dfx 2D driver reads its room from cmdRdPtrL alone - a read pointer not above its own is a FIFO free to its
     * end - so after a lap written with the reader still at the base it writes over the words not run. A guest whose
     * FIFO writes do not trap (pt_vsa100_view_fault) writes a lap of a window's pixels between two services:
     * u758zzm8e - the reader ran the next lap's first packet, 16 339 words, on the last lap's depth and stopped on a
     * pixel at 0x10f4c with 62 943 words left; the desktop stood. No ring holds more packets than 256 pages of
     * words; one that waits (a retrace) leaves the rest to the service, as before. */
    if (bar == 0 && ((a & ~3u) == 0x80028 || (a & ~3u) == 0x80058))
        pt_vsa100_pair_service(p, 256 * 1024);
    return rc;
}
static int pair_mmio(PtVsa100Pair *p, unsigned fn, unsigned bar, uint32_t a, unsigned n, int wr, uint32_t *value) {
    if (!p || fn > 1)
        return PT_VSA_UNMAPPED;
    if (!value || (n != 1 && n != 2 && n != 4) || (a & (n - 1)))
        return PT_VSA_REJECT;
    PtVsa100 *m = p->chip[0], *s = p->chip[1];
    if (m->fifo_mirror)
        pt_vsa100_fifo_harvest(m); /* the slave's words with the master's (it counts them only so) */
    if (p->exec && wr && bar == 0 && a >= 0x200000 && a < 0x600000 && pt_vsa100_draw_reg((a >> 2) & 255))
        m->exec_skips++; /* a 3D register of one chip written by the CPU: the states of the pair part */
    if (fn) {
        if ((bar == 6 && !s->rom_size) ||
            (bar == 1 && (s->pci[0x40 / 4] & 0x6800) == 0x6800 && (s->pci[0x8c / 4] & 0x1c000000)))
            return PT_VSA_UNMAPPED;
        return pt_vsa100_mmio(s, bar, a, n, wr, value);
    }
    unsigned remote;
    uint32_t theirs;
    if (slave_owns(p, bar, a, &theirs))
        return pair_mmio(p, 1, bar, theirs, n, wr, value);
    if (!snooped(p, bar, a, &remote))
        return pt_vsa100_mmio(m, bar, a, n, wr, value);
    if (bar == 1)
        return wr ? pt_vsa100_lfb_pair_write(m, s, a, remote, n, *value)
                  : pt_vsa100_lfb_read(m, s, a, remote, n, value);
    if (wr) {
        /* Napalm snoops BAR1 writes. BAR0 has a separate enable for init registers. */
        int init = bar == 0 && a < 0x80000 && (a & 255) >= 4 && (a & 255) < 0x5c;
        if (p->snoop_bar0 && bar == 0 && !(a < 0x80000 && (a & 255) < 0x5c))
            init = 1; /* PtVsa100Pair.snoop_bar0: the rest of BAR0 as well */
        if (init && (s->pci[0x40 / 4] & (1u << 30))) {
            int rc = pt_vsa100_mmio(s, bar, remote, n, 1, value);
            if (rc != PT_VSA_OK)
                return rc;
        }
    }
    return pt_vsa100_mmio(m, bar, a, n, wr, value);
}
/* The slave genlocked to the master while the master shows its lines over the SLI wire (master cfgVideoCtrl0 bit 0,
 * slave bits 0 and 1): one sync for both chips, as the board's SLI connector carries it. */
void pt_vsa100_pair_clock(PtVsa100Pair *p, uint64_t ns) {
    PtVsa100 *master = p->chip[0], *slave = p->chip[1];
    pt_vsa100_clock(master, ns);
    int locked = (master->pci[0x80 / 4] & 1) && (slave->pci[0x80 / 4] & 3) == 3;
    if (locked && !slave->genlock)
        slave->genlock_seen = master->retraces;
    slave->genlock = locked ? master : NULL;
    pt_vsa100_clock(slave, ns);
}
/* Whether one stream feeds both chips' FIFOs: FIFO 0 counted, at the same place and size on both (the other off), and
 * the slave snooping the master's writes there at the same addresses - or the master's lent words mirrored. */
static int pair_streams(const PtVsa100Pair *p) {
    PtVsa100 *m = p->chip[0], *s = p->chip[1];
    unsigned remote = 0;
    uint32_t ring = m->cmd[8] << 12;
    return p->run_by_one && pt_vsa100_fifo_same(m, s) && !(m->cmd[8 + 12 + 1] & 0x100) &&
           !(s->cmd[8 + 12 + 1] & 0x100) && !m->fifo[0].call && !s->fifo[0].call &&
           (m->fifo_mirror == s || (snooped(p, 1, ring, &remote) && remote == ring));
}
/* Both chips run by one (PtVsa100.exec_partner) from a point where both readers are at the same word with no packet
 * half done; back to a chip each once the slave, stepped without its writes, is there again. */
static void pair_runs(PtVsa100Pair *p, int on) {
    PtVsa100 *m = p->chip[0], *s = p->chip[1];
    if (on == !!p->exec)
        return;
    if (on) {
        if (!pt_vsa100_fifo_level(s, m) || m->fifo[0].progress || s->fifo[0].progress)
            return;
        m->exec_skips = s->exec_skips = 0;
        m->exec_partner = s;
    } else {
        if (!pt_vsa100_fifo_level(s, m))
            return;
        pt_vsa100_gpu_sync(s); /* the master's copies of its rows back */
        m->exec_partner = NULL;
    }
    p->exec = (unsigned)on;
}
/* One command of a chip's FIFOs. A fifo_mirror runs no word the master has not run: the master gives it each word as it
 * runs it (vsa100_fifo.c get()). Run by one, the master runs the stream for both and the slave's FIFO follows it
 * without its writes. */
static unsigned pair_step(PtVsa100Pair *p, unsigned fn) {
    PtVsa100 *m = p->chip[0], *s = p->chip[1];
    pair_runs(p, pair_streams(p));
    if (p->exec) {
        if (!fn)
            return pair_streams(p) ? pt_vsa100_service(m, 1) : 0; /* the slave to the same word first */
        if (pt_vsa100_fifo_level(s, m))
            return 0;
        s->fifo_dry = 1;
        unsigned ran = pt_vsa100_service(s, 1);
        s->fifo_dry = 0;
        return ran;
    }
    if (fn && m->fifo_mirror == s && pt_vsa100_fifo_level(s, m))
        return 0;
    return pt_vsa100_service(p->chip[fn], 1);
}
unsigned pt_vsa100_pair_service_words(PtVsa100Pair *p, unsigned budget, uint64_t words, int *cut) {
    unsigned done = 0;
    uint64_t start = p->chip[0]->fifo_words + p->chip[1]->fifo_words;
    if (cut)
        *cut = 0;
    while (done < budget) {
        if (p->chip[0]->fifo_words + p->chip[1]->fifo_words - start >= words) {
            if (cut)
                *cut = 1;
            break;
        }
        unsigned fn = p->next;
        if (!pair_step(p, fn)) {
            fn ^= 1;
            if (!pair_step(p, fn))
                break;
        }
        p->next = fn ^ 1;
        ++done;
    }
    return done;
}
unsigned pt_vsa100_pair_service(PtVsa100Pair *p, unsigned budget) {
    return pt_vsa100_pair_service_words(p, budget, UINT64_MAX, NULL);
}
int pt_vsa100_pair_irq_line(const PtVsa100Pair *p) {
    return pt_vsa100_irq_line(p->chip[0]) || pt_vsa100_irq_line(p->chip[1]);
}
/* Beside a card that has the Mac's screen: this one's picture goes to the window while it is Glide's full screen -
 * the overlay on and the card's desktop off (vidProcCfg bits 8 and 7). The 3dfx driver's mode set, and its release of
 * the board when the game ends or steps aside (hrmReleaseExclusiveMode: DMSetDisplayMode of the saved mode), go
 * through "no desktop, no overlay" and end with the desktop on; a video in a window of the card's desktop has the
 * overlay with the desktop. show (PT_SHOW): "v5" always, "radeon" never, anything else ("auto") the rule. */
int pt_vsa100_pair_shows(const PtVsa100Pair *p, const char *show) {
    if (show && (show[0] == 'v' || show[0] == 'r'))
        return show[0] == 'v';
    return (p->chip[0]->io[92 / 4] & 0x180) == 0x100;
}
static int matches(unsigned y, unsigned mask_pair, unsigned invert) {
    return ((y & (mask_pair & 255)) == ((mask_pair >> 8) & 255)) ^ (int)(invert & 1);
}
/* What shows the slave's lines: the slave itself, or - its own video processor off (vidProcCfg bit 0), as a driver may
 * leave it in SLI - the master's video registers on the slave's memory. Its own registers then show its desktop,
 * while the master shows the game through the overlay, page-flipped: the slave's own registers would show the buffer
 * the desktop start named, a frame of three before. NULL: no memory for the copy. */
static const PtVsa100 *pair_video(PtVsa100Pair *p) {
    PtVsa100 *slave = p->chip[1];
    if (slave->io[0x5c / 4] & 1)
        return slave;
    if (!p->look && !(p->look = malloc(sizeof *p->look)))
        return NULL;
    memcpy(p->look, p->chip[0], sizeof *p->look);
    p->look->ram = slave->ram;
    p->look->gpu = NULL;
    return p->look;
}
void pt_vsa100_pair_touch_shown(PtVsa100Pair *p) {
    if (!p)
        return;
    pt_vsa100_touch_shown(p->chip[0]);
    if (p->chip[0]->pci[0x80 / 4] & 1)
        pt_vsa100_touch_shown_as(p->chip[1], (p->chip[1]->io[0x5c / 4] & 1) ? p->chip[1] : p->chip[0]);
}
int pt_vsa100_pair_shown_busy(PtVsa100Pair *p) {
    if (!p)
        return 0;
    int busy = pt_vsa100_shown_busy_as(p->chip[0], p->chip[0]);
    if (p->chip[0]->pci[0x80 / 4] & 1)
        busy |= pt_vsa100_shown_busy_as(p->chip[1], (p->chip[1]->io[0x5c / 4] & 1) ? p->chip[1] : p->chip[0]);
    return busy;
}
unsigned pt_vsa100_pair_shown_keep(PtVsa100Pair *p) {
    if (!p)
        return UINT32_MAX;
    unsigned keep = pt_vsa100_shown_keep_as(p->chip[0], p->chip[0]);
    if (p->chip[0]->pci[0x80 / 4] & 1) {
        unsigned other = pt_vsa100_shown_keep_as(p->chip[1], (p->chip[1]->io[0x5c / 4] & 1) ? p->chip[1] : p->chip[0]);
        keep = other < keep ? other : keep;
    }
    return keep;
}
int pt_vsa100_pair_older(PtVsa100Pair *p, int on) {
    if (!p || !on == !p->older)
        return 0;
    unsigned chips = (p->chip[0]->pci[0x80 / 4] & 1) ? 2 : 1, mask = on ? 0 : p->older & 3;
    for (unsigned i = 0; on && i < 2; i++)
        if (p->chip[0]->raster.before[i] && (chips == 1 || p->chip[1]->raster.before[i]))
            mask |= 1u << i;
    for (unsigned c = 0; c < chips; c++)
        for (unsigned i = 0; i < 2; i++)
            if (mask >> i & 1) {
                uint32_t *reg = &p->chip[c]->io[(i ? 0xfc : 0xe4) / 4], *before = &p->chip[c]->raster.before[i];
                uint32_t was = *reg;
                *reg = *before & 0x3ffffff;
                *before = was | 0x80000000u;
            }
    p->older = on && mask ? mask | 4 : 0;
    return on && mask;
}
uint64_t pt_vsa100_pair_shown_hash(PtVsa100Pair *p) {
    if (!p)
        return 0;
    uint64_t h = pt_vsa100_shown_hash(p->chip[0]);
    if (p->chip[0]->pci[0x80 / 4] & 1) {
        const PtVsa100 *video = pair_video(p);
        h = h * 31 + (video ? pt_vsa100_shown_hash(video) : 0);
        for (unsigned a = 0x80; a <= 0x88; a += 4)
            h = h * 31 + ((uint64_t)p->chip[0]->pci[a / 4] << 32 | p->chip[1]->pci[a / 4]);
    }
    return h;
}
/* The SLI picture's checks before a pixel is read, on the chips as they are (frozen: 0) or on their copies. */
static int pair_rgba_fits(const PtVsa100 *master, size_t bytes, size_t pitch, PtVsaDisplay *d) {
    unsigned mc = master->pci[0x80 / 4];
    pt_vsa100_display(master, d);
    if (!d->width || !d->height || !d->enabled || pitch < 4 * d->width || bytes < 4 * d->width ||
        (d->height > 1 && pitch > (bytes - 4 * d->width) / (d->height - 1)))
        return 0;
    unsigned divider = (mc >> 12) & 7;
    return !(mc & 2) && divider <= 5;
}
static void freeze_chip(PtVsa100 *to, const PtVsa100 *from, uint8_t *ram) {
    memcpy(to, from, sizeof *to);
    to->ram = ram;
    to->gpu = NULL;
}
int pt_vsa100_pair_freeze(PtVsa100Pair *p, size_t bytes, size_t pitch) {
    if (!p)
        return 0;
    if (!p->frozen && !(p->frozen = malloc(3 * sizeof *p->frozen)))
        return 0;
    const PtVsa100 *master = p->chip[0], *slave = p->chip[1];
    PtVsaDisplay d;
    if ((master->pci[0x80 / 4] & 1) && pair_rgba_fits(master, bytes, pitch, &d)) {
        /* Both chips swap at the same retrace once both have reached the swap; the one that reached it first shows
         * its new frame while the other still draws the old one into its bands. The picture of such a moment is not
         * taken: the last one stands until the other chip has swapped too - unless it is idle, with no swap to come (a
         * swap sent to one chip alone). */
        uint32_t now[2][2] = {{master->io[0xe4 / 4], master->io[0xfc / 4]},
                              {slave->io[0xe4 / 4], slave->io[0xfc / 4]}};
        int moved[2] = {memcmp(now[0], p->shown[0], sizeof now[0]) != 0,
                        memcmp(now[1], p->shown[1], sizeof now[1]) != 0};
        if (moved[0] != moved[1]) {
            PtVsa100 *late = moved[0] ? p->chip[1] : p->chip[0];
            if (late->raster.swaps || pt_vsa100_fifo_busy(late))
                return 0;
        }
        memcpy(p->shown, now, sizeof now);
    }
    freeze_chip(&p->frozen[0], master, master->ram);
    freeze_chip(&p->frozen[1], slave, slave->ram);
    return 1;
}
int pt_vsa100_pair_rgba(PtVsa100Pair *p, uint8_t *dst, size_t bytes, size_t pitch) {
    return pt_vsa100_pair_freeze(p, bytes, pitch) && pt_vsa100_pair_rgba_frozen(p, dst, bytes, pitch);
}
int pt_vsa100_pair_rgba_frozen(PtVsa100Pair *p, uint8_t *dst, size_t bytes, size_t pitch) {
    if (!p || !dst || !p->frozen)
        return 0;
    const PtVsa100 *master = &p->frozen[0], *slave = &p->frozen[1];
    unsigned mc = master->pci[0x80 / 4], sc = slave->pci[0x80 / 4];
    if (!(mc & 1))
        return pt_vsa100_rgba(master, dst, bytes, pitch);
    PtVsaDisplay d;
    if (!pair_rgba_fits(master, bytes, pitch, &d))
        return 0;
    unsigned divider = (mc >> 12) & 7;
    /* The slave's lines come over the SLI wire in the master's timing, its own video processor on or off (a driver may
     * leave it off, showing only the cursor on black): pair_video's choice, of the copies. Each display decoded once a
     * frame, not once a pixel. */
    const PtVsa100 *video = slave;
    if (!(slave->io[0x5c / 4] & 1)) {
        freeze_chip(&p->frozen[2], master, slave->ram);
        video = &p->frozen[2];
    }
    PtVsaDisplay e;
    pt_vsa100_display(video, &e);
    e.enabled = 1;
    if (!(p->lines[0] = pt_vsa100_lines(p->lines[0], master)) || !(p->lines[1] = pt_vsa100_lines(p->lines[1], video)))
        return 0;
    unsigned row[2] = {0, 0};
    for (unsigned y = 0; y < d.height; y++) {
        int fetch[2] = {matches(y, master->pci[0x84 / 4], mc >> 8),
                        matches(y, slave->pci[0x84 / 4], sc >> 8)};
        int wants_aa = matches(y, master->pci[0x88 / 4], mc >> 10);
        unsigned mux = (mc >> (wants_aa ? 4 : 6)) & 3;
        int wire = (sc & 3) == 3 && (matches(y, slave->pci[0x88 / 4], sc >> 10) || (sc & (1u << 15)));
        int crt = matches(y, master->pci[0x84 / 4] >> 16, mc >> 9);
        if (crt && (mux == 3 || (mux != 2 && !fetch[0]) || (mux && (!wire || !fetch[1]))))
            return 0;
        static const PtVsaRgb none[1];
        const PtVsaRgb *local = none, *other = none;
        if (crt && mux != 2 && !(local = pt_vsa100_line(master, &d, p->lines[0], row[0], y)))
            return 0;
        if (crt && mux && !(other = pt_vsa100_line(video, &e, p->lines[1], row[1], y)))
            return 0;
        unsigned lx = local != none, ox = other != none;
        for (unsigned x = 0; x < d.width; x++) {
            unsigned rgb[3] = {0};
            if (crt) {
                for (unsigned c = 0; c < 3; c++) {
                    unsigned level = (local[x * lx][c] + other[x * ox][c]) >> divider;
                    rgb[c] = level > 255 ? 255 : level;
                }
                if (!pt_vsa100_cursor_in(master, &d, x, y, rgb))
                    return 0;
            }
            uint8_t *q = dst + y * pitch + 4 * x;
            q[0] = rgb[0];
            q[1] = rgb[1];
            q[2] = rgb[2];
            q[3] = 255;
        }
        row[0] += fetch[0];
        row[1] += fetch[1];
    }
    return 1;
}
