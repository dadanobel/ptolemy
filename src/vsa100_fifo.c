/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Napalm r1.13, chapters 13-15 (numbering in the body). PCI frame-buffer FIFOs. */
#include "pt_vsa100.h"
#include <stdio.h>
#include <string.h>

enum { BASE, SIZE, BUMP, RP, RPH, MIN, RESERVED, MAX, STATUS, DEPTH, HOLES };
enum { ENABLE = 0x100, AGP = 0x200, SOFTWARE = 0x400, PTRMASK = 0x1fffffc };
static uint32_t *bank(PtVsa100 *v, unsigned id) {
    return &v->cmd[8 + id * 12];
}
static unsigned capacity(const uint32_t *r) {
    return ((r[SIZE] & 255) + 1) * 4096;
}
static unsigned base(const uint32_t *r) {
    return r[BASE] << 12;
}
static int local(const uint32_t *r) {
    return (r[SIZE] & (AGP | ENABLE)) == ENABLE && r[BASE] < (PT_VSA_RAM >> 12) &&
           capacity(r) <= PT_VSA_RAM - base(r);
}
static unsigned ahead(const uint32_t *r, unsigned addr, unsigned bytes) {
    return base(r) + (addr - base(r) + bytes) % capacity(r);
}
static void ready(PtVsa100 *v, unsigned id) {
    if (!v->fifo[id].ready)
        v->fifo[id].ready = ++v->fifo_seq;
}
/* A command FIFO in the card's memory that counts its writes (hole counting, cmdBaseSize bit 10 off: F/A-18 Korea's
 * Glide) trapped every word - 250-460 thousand exits a second, 30-60 % of the time (b6-006). Its granules are lent to
 * the CPU like a bumped FIFO's (pt_vsa100_view_fault), and the words it wrote are counted afterwards, before every
 * trapped access of the card and every service (pt_vsa100_fifo_harvest): a word of the ring that the guest has not
 * written in this lap holds its marker - written over the whole ring when the FIFO is set up or its pointers are
 * written, and over each word the reader has run - so the words from the free end up to the first marker are the
 * guest's, counted in the order it wrote them, as traps would have counted them. The reader takes them from the view
 * (pt_vsa100_view_fetch). The free part of such a ring reads as markers, not as the commands of the lap before.
 * A marker with a written word after it is a word the guest has still to write - a driver may write words behind a
 * packet's header before the header - or one it wrote with exactly its marker's value
 * (1 in 2^32).
 * It is taken for written once the guest has polled the card twice since the harvest first stopped there - read its
 * status or a FIFO's read pointer, depth or hole count (pt_vsa100_mmio): the guest writes a packet whole before it
 * polls for room or for the end, and two polls are not one read by a retrace handler between a packet's words. Taking it after 64 harvests ran markers as packet
 * headers when the vCPU was held up between the body and the header. */
uint32_t pt_vsa100_fifo_mark(uint32_t address) {
    return 0x7fc5a3b1u ^ address * 0x9e3779b1u;
}
static int counted(const uint32_t *r) {
    return local(r) && !(r[SIZE] & SOFTWARE);
}
static uint32_t word_at(PtVsa100 *v, unsigned a) {
    pt_vsa100_view_fetch(v, a);
    const uint8_t *b = v->ram + a;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
/* A counted word: in the mirror's memory as well, counted there as its trapped write would have been
 * (PtVsa100.fifo_mirror). */
static void counted_word(PtVsa100 *v, unsigned a) {
    pt_vsa100_fifo_written(v, a, 4);
    PtVsa100 *m = v->fifo_mirror;
    if (m && a <= PT_VSA_RAM - 4) {
        memcpy(m->ram + a, v->ram + a, 4);
        pt_vsa100_fifo_written(m, a, 4);
    }
}
int pt_vsa100_fifo_same(PtVsa100 *v, PtVsa100 *other) {
    int any = 0;
    for (unsigned id = 0; id < 2; id++) {
        const uint32_t *r = bank(v, id), *q = bank(other, id);
        if (!counted(r))
            continue;
        if (!counted(q) || r[BASE] != q[BASE] || (r[SIZE] & 0x7ff) != (q[SIZE] & 0x7ff))
            return 0;
        any = 1;
    }
    return any;
}
int pt_vsa100_fifo_mirrors(PtVsa100 *v, PtVsa100 *other) {
    int any = 0;
    for (unsigned id = 0; id < 2; id++) {
        const uint32_t *r = bank(v, id), *q = bank(other, id);
        if (!counted(r))
            continue;
        if (!counted(q) || r[BASE] != q[BASE] || (r[SIZE] & 0x700) != (q[SIZE] & 0x700) ||
            (r[SIZE] & 0xff) > (q[SIZE] & 0xff))
            return 0;
        any = 1;
    }
    return any;
}
int pt_vsa100_fifo_level(PtVsa100 *v, PtVsa100 *master) {
    for (unsigned id = 0; id < 2; id++) {
        const uint32_t *r = bank(v, id), *q = bank(master, id);
        if (counted(q) && r[RP] != q[RP])
            return 0;
    }
    return 1;
}
static void mark_ring(PtVsa100 *v, const uint32_t *r) {
    for (unsigned a = base(r); a < base(r) + capacity(r); a += 4)
        pt_vsa100_view_store(v, a, pt_vsa100_fifo_mark(a));
}
void pt_vsa100_fifo_harvest(PtVsa100 *v) {
    /* with no granule lent as well: words the CPU wrote through one before it went back are still to count */
    for (unsigned id = 0; v && id < 2; id++) {
        uint32_t *r = bank(v, id);
        PtVsaFifo *f = &v->fifo[id];
        if (!counted(r) || r[DEPTH] > capacity(r) / 4)
            continue;
        unsigned cap = capacity(r), start = base(r);
        /* The holes first: a word trapped past words the CPU wrote into a lent granule (a header at its packet's end
         * once the granule had gone back) made them holes, and the harvest below reads on from the end of the holes
         * only - they stayed holes, the depth short of a packet whose words were all there, and the reader waited for
         * them with the guest waiting for it. A word not its marker is one the guest wrote in this lap: the ring is
         * marked where it was run. */
        if (r[HOLES]) {
            unsigned a = r[MIN] == start + cap ? start : r[MIN], end = r[MAX] == start + cap ? start : r[MAX];
            for (unsigned k = 0; r[HOLES] && a != end && k < cap / 4 && a >= start && a - start < cap;
                 k++, a = ahead(r, a, 4)) {
                unsigned w = (a - start) / 4;
                if (!(f->seen[w / 8] & (1u << (w % 8))) && word_at(v, a) != pt_vsa100_fifo_mark(a))
                    counted_word(v, a);
            }
        }
        for (unsigned turns = 0; turns < 2; turns++) {
            /* the free part: from the furthest word counted (the end of the holes, else the first word not yet
             * readable) up to the reader */
            unsigned first = r[MIN] == start + cap ? start : r[MIN], end = r[MAX] == start + cap ? start : r[MAX];
            unsigned held = r[HOLES] ? ((end + cap - first) % cap ? (end + cap - first) % cap : cap) : 0;
            unsigned a = r[HOLES] ? end : first, room = cap - 4 * r[DEPTH] - held;
            if (first < start || first - start >= cap || end < start || end - start >= cap || held > cap - 4 * r[DEPTH])
                break;
            /* and never past the reader. The depth counts no word a JMP skipped at the end of the ring, so the room
             * it leaves takes them for free: with the reader still behind such a JMP when the guest had wrapped and
             * written up to the frontier, the free part seemed to reach past the base, the base was counted a second
             * time and the reader ran past the frontier. With nothing to read the reader holds no word and the whole
             * ring is free. */
            if (!f->call && (r[DEPTH] || r[HOLES]) && r[RP] >= start && r[RP] - start < cap) {
                unsigned gap = (r[RP] + cap - a) % cap;
                room = room < gap ? room : gap;
            }
            int at_end = 0; /* stopped where the written words end, not at a word still to be written */
            for (; room; room -= 4) {
                uint32_t mark = pt_vsa100_fifo_mark(a);
                if (word_at(v, a) == mark) {
                    unsigned next = ahead(r, a, 4);
                    /* the last word of the ring before the base is a word a JMP skipped, not a header to come: with
                     * the JMP one word before the end, the base written after it took that word for written and the
                     * reader, at the base already, ran a word past aMin */
                    if (room < 8 || next == start || word_at(v, next) == pt_vsa100_fifo_mark(next)) {
                        f->stuck = 0;
                        at_end = 1;
                        break;
                    }
                    if (!f->stuck || f->stuck_at != a) {
                        f->stuck_at = a, f->stuck = 1, f->stuck_polls = v->polls;
                        break;
                    }
                    if (v->polls - f->stuck_polls < 2)
                        break;
                }
                f->stuck = 0;
                counted_word(v, a);
                a = ahead(r, a, 4);
            }
            /* stopped short of the base with the base free: the guest wrapped (a JMP) and went on from there - at the
             * end of what it wrote, not at a header it has still to write before the JMP */
            if (!room || !at_end || a == start || !((start + cap - a) % cap < room) || word_at(v, start) == pt_vsa100_fifo_mark(start))
                break;
            counted_word(v, start);
        }
    }
}
void pt_vsa100_fifo_clock(PtVsa100 *v, uint64_t ns, uint64_t mclk_hz) {
    const uint32_t control = v->cmd[0x84 / 4];
    if (!(control & (1u << 22)))
        return;
    uint64_t threshold = (uint64_t)(control & 0x3fffff) * 1000000000;
    if (!threshold)
        threshold = 1;
    for (unsigned id = 0; id < 2; id++) {
        PtVsaFifo *f = &v->fifo[id];
        if (!bank(v, id)[HOLES] || !local(bank(v, id))) {
            f->hole_time = 0;
            continue;
        }
        if (f->hole_time >= threshold)
            continue;
        __uint128_t elapsed = (__uint128_t)ns * mclk_hz + f->hole_time;
        f->hole_time = elapsed < threshold ? (uint64_t)elapsed : threshold;
        if (f->hole_time == threshold && (v->intr & (1u << 20)))
            v->intr |= 1u << 22;
    }
}
void pt_vsa100_fifo_reset(PtVsa100 *v) {
    pt_vsa100_view_unlend(v);
    memset(v->cmd, 0, sizeof v->cmd);
    v->cmd[0x80 / 4] = 7u << 5;
    memset(v->fifo, 0, sizeof v->fifo);
    v->fifo_seq = 0;
}
int pt_vsa100_fifo_reg(PtVsa100 *v, uint32_t off, unsigned size, int write, uint32_t *value) {
    if (!v || !value || (size != 1 && size != 2 && size != 4) || (off & (size - 1)))
        return PT_VSA_REJECT;
    const unsigned pos = off & ~3u, shift = (off & 3) * 8;
    const uint32_t field = size == 4 ? UINT32_MAX : (1u << (size * 8)) - 1, lanes = field << shift;
    static const uint32_t masks[] = {0xffffff, 0x7ff,   0xffff, ~0u,     15,    PTRMASK,
                                     0,        PTRMASK, 0,      0xfffff, 0xffff};
    if (pos == 0x80 || pos == 0x84) {
        uint32_t *p = &v->cmd[pos / 4];
        if (write) {
            *p = ((*p & ~lanes) | ((*value << shift) & lanes)) & (pos == 0x80 ? 0xfff : 0x7fffff);
            if (pos == 0x84)
                v->fifo[0].hole_time = v->fifo[1].hole_time = 0;
        } else
            *value = (*p >> shift) & field;
        return PT_VSA_OK;
    }
    if (pos < 0x20 || pos > 0x78)
        return PT_VSA_UNMAPPED;
    unsigned id = (pos - 0x20) / 0x30, index = ((pos - 0x20) % 0x30) / 4;
    if (index > HOLES || index == RESERVED)
        return PT_VSA_UNMAPPED;
    uint32_t *r = bank(v, id), data = r[index];
    PtVsaFifo *f = &v->fifo[id];
    if (!write) {
        if (index == BUMP)
            return pt_vsa100_reject(v, PT_VSA_CMD, off, 0);
        if (index == STATUS)
            data =
                (1u << 28) | (1u << 24) | ((!r[DEPTH]) * 3u << 25) | (f->call ? (1u << 27) | (1u << 16) : 0);
        if (index == HOLES)
            data &= 0xffff;
        *value = (data >> shift) & field;
        return PT_VSA_OK;
    }
    if (index == STATUS)
        return PT_VSA_OK;
    if (index == MIN || index == MAX)
        data = (data - 4) & PTRMASK;
    data = ((data & ~lanes) | ((*value << shift) & lanes)) & masks[index];
    if (index == BUMP) {
        if (r[SIZE] & SOFTWARE) {
            if (data > capacity(r) / 4 || r[DEPTH] > capacity(r) / 4 - data)
                return pt_vsa100_reject(v, PT_VSA_CMD, off, 1);
            r[DEPTH] += data;
            if (data && local(r)) {
                r[MIN] = r[MAX] = ahead(r, r[MIN], 4 * data);
                ready(v, id);
            }
        }
        return PT_VSA_OK;
    }
    if (index == BASE || index == SIZE || (counted(r) && index != BUMP))
        pt_vsa100_view_unlend(v); /* the FIFO's memory is another, or counted from now on; its pointers move */
    if (index == SIZE && (data & ENABLE) &&
        ((data & AGP) || r[BASE] >= PT_VSA_RAM / 4096 || (((data & 255) + 1) * 4096) > PT_VSA_RAM - base(r)))
        return pt_vsa100_reject(v, PT_VSA_CMD, off, 1);
    if (index == SIZE && ((r[SIZE] ^ data) & (ENABLE | AGP | SOFTWARE | 255)))
        memset(f, 0, sizeof *f);
    if (index == RP || index == BASE) {
        f->call = 0;
        f->fault = 0;
        f->progress = 0;
    }
    if (index == MIN || index == MAX)
        data = (data + 4) & PTRMASK;
    r[index] = data;
    if (counted(r))
        mark_ring(v, r); /* nothing in the ring is written in this lap (pt_vsa100_fifo_harvest) */
    if ((r[DEPTH] || f->call) && local(r))
        ready(v, id);
    return PT_VSA_OK;
}

/* Would a write of BAR1 into these bytes of the card's memory count for a command FIFO there? */
int pt_vsa100_fifo_holds(const PtVsa100 *v, uint32_t addr, uint32_t bytes) {
    for (unsigned id = 0; id < 2; id++) {
        const uint32_t *r = &v->cmd[8 + id * 12];
        if (local(r) && !(r[SIZE] & SOFTWARE) && addr < base(r) + capacity(r) && base(r) < addr + bytes)
            return 1;
    }
    return 0;
}
/* Are these bytes of the card's memory wholly a command FIFO whose depth software bumps (cmdBaseSize bit 10: no hole
 * counting)? A write into them is not seen by the card until the bump, and then only as the word it left there. */
int pt_vsa100_fifo_lends(const PtVsa100 *v, uint32_t addr, uint32_t bytes) {
    for (unsigned id = 0; id < 2; id++) {
        const uint32_t *r = &v->cmd[8 + id * 12];
        if (local(r) && (r[SIZE] & SOFTWARE) && addr >= base(r) && bytes <= capacity(r) &&
            addr - base(r) <= capacity(r) - bytes)
            return 1;
    }
    return 0;
}
/* Are these bytes of the card's memory wholly a command FIFO that counts its writes (lent all the same: the words are
 * counted by pt_vsa100_fifo_harvest)? */
int pt_vsa100_fifo_counts(const PtVsa100 *v, uint32_t addr, uint32_t bytes) {
    for (unsigned id = 0; id < 2; id++) {
        const uint32_t *r = &v->cmd[8 + id * 12];
        if (counted(r) && addr >= base(r) && bytes <= capacity(r) && addr - base(r) <= capacity(r) - bytes)
            return 1;
    }
    return 0;
}
/* Whether pt_vsa100_fifo_service has a command to run, which could write the card's memory (step() returns at once
 * otherwise). */
int pt_vsa100_fifo_busy(const PtVsa100 *v) {
    for (unsigned id = 0; id < 2; id++) {
        const uint32_t *r = &v->cmd[8 + id * 12];
        if (local(r) && !v->fifo[id].fault && (r[DEPTH] || v->fifo[id].call))
            return 1;
    }
    return 0;
}
/* The bitmap records only words not yet made visible to the reader. */
void pt_vsa100_fifo_written(PtVsa100 *v, uint32_t addr, unsigned bytes) {
    for (unsigned id = 0; id < 2; id++) {
        uint32_t *r = bank(v, id);
        if (!local(r) || (r[SIZE] & SOFTWARE) || addr < base(r) || addr - base(r) >= capacity(r))
            continue;
        if (bytes != 4 || (addr & 3)) {
            pt_vsa100_reject(v, PT_VSA_CMD, addr, 1);
            continue;
        }
        unsigned cap = capacity(r), start = base(r), first = r[MIN];
        if (first == start + cap)
            first = start;
        if (first < start || first - start >= cap || r[MAX] < start || r[MAX] - start > cap ||
            r[DEPTH] > cap / 4) {
            pt_vsa100_reject(v, PT_VSA_CMD, addr, 1);
            continue;
        }
        uint8_t *seen = v->fifo[id].seen;
        if (addr == start && first != start && !(seen[0] & 1)) {
            /* Napalm r1.13 13.1.1-13.1.3: software wraps with a packet 0 JMP to the beginning and writes on from
             * there; the words between the JMP and the rollover address are never written, so they are not holes. */
            for (unsigned w = (first - start) / 4; w < cap / 4; w++)
                seen[w / 8] &= (uint8_t)~(1u << (w % 8));
            r[HOLES] = 0;
            r[MIN] = r[MAX] = first = start;
        }
        unsigned pending = r[HOLES] ? (r[MAX] + cap - first) % cap : 0;
        if (!pending && r[HOLES])
            pending = cap;
        unsigned distance = (addr + cap - first) % cap, word = (addr - start) / 4;
        if ((seen[word / 8] & (1u << (word % 8))) || distance >= cap - 4 * r[DEPTH])
            continue;
        seen[word / 8] |= (uint8_t)(1u << (word % 8));
        if (!pending || distance >= pending) {
            r[HOLES] += (distance - pending) / 4;
            r[MAX] = addr + 4;
        } else if (r[HOLES])
            --r[HOLES];
        if (!r[HOLES])
            v->fifo[id].hole_time = 0;
        while (r[DEPTH] < cap / 4) {
            unsigned idx = (first - start) / 4, bit = 1u << (idx % 8);
            if (!(seen[idx / 8] & bit))
                break;
            seen[idx / 8] &= (uint8_t)~bit;
            r[MIN] = first + 4;
            first = ahead(r, first, 4);
            ++r[DEPTH];
            ready(v, id);
        }
    }
}

typedef struct {
    PtVsa100 *v;
    uint32_t *r;
    PtVsaFifo *f;
    unsigned ptr, count, issued;
    uint32_t h;
} Packet;
/* Word i of the packet, from the FIFO or the called buffer - as the CPU last wrote it when the granule is lent. */
static uint32_t get(const Packet *p, unsigned i) {
    unsigned a = p->f->call ? p->ptr + 4 * i : ahead(p->r, p->ptr, 4 * i);
    pt_vsa100_view_fetch(p->v, a); /* a word the CPU wrote into a lent granule */
    const uint8_t *b = p->v->ram + a;
    /* the word as it runs here is the mirror's too: the CPU may write a counted word again before it runs (the header
     * the harvest took for written after two polls), and the master takes it from the view as it is now */
    if (p->v->fifo_mirror && !p->f->call && a <= PT_VSA_RAM - 4)
        memcpy(p->v->fifo_mirror->ram + a, b, 4);
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
/* One register or memory write of a packet through the BARs as the CPU's would be. A packet resumed after a WAIT skips
 * the writes already done (progress). */
static int send(Packet *p, unsigned bar, unsigned address, unsigned bytes, uint32_t data) {
    if (p->issued++ < p->f->progress)
        return PT_VSA_OK;
    PtVsa100 *v = p->v, *other = v->exec_partner;
    if (v->fifo_dry) { /* the slave of a pair run by its master: the master did this write here (exec_partner) */
        ++p->f->progress;
        return PT_VSA_OK;
    }
    /* a write the slave is to take as well: not while it would wait and the master not (a swap queued on one) */
    if (other && pt_vsa100_lfb_stalled(other) && !pt_vsa100_lfb_stalled(v))
        return PT_VSA_WAIT;
    uint32_t theirs = data;
    other = other && !p->f->call && p->f == &v->fifo[0] ? other : NULL;
    if (other)
        other->shared_n = other->shared_at = 0;
    v->fifo_dispatch = 1;
    v->exec_lead = other != NULL;
    int rc = pt_vsa100_mmio(v, bar, address, bytes, 1, &data);
    v->exec_lead = 0;
    v->fifo_dispatch = 0;
    if (rc == PT_VSA_OK && other) {
        other->fifo_dispatch = 1;
        other->exec_follow = 1;
        int theirs_rc = pt_vsa100_mmio(other, bar, address, bytes, 1, &theirs);
        other->exec_follow = 0;
        other->fifo_dispatch = 0;
        if (theirs_rc != PT_VSA_OK) {
            static unsigned shown;
            if (shown++ < 8)
                fprintf(stderr, "voodoo5 pair: the slave refused the master's write %x (%d)\n", address, theirs_rc);
        }
    }
    if (rc == PT_VSA_OK)
        ++p->f->progress;
    return rc;
}
/* A packet 5 into the texture download aperture with no byte disabled, from its first word: its words go to the chip,
 * and to the slave as send() gives them, in runs of up to 1024 (pt_vsa100_fifo_download) - not a BAR0 write each. */
static int download(Packet *p, unsigned a) {
    PtVsa100 *v = p->v, *other = v->exec_partner;
    unsigned n = p->count - 2;
    uint32_t w[1024];
    if (!v->fifo_dry) {
        if (other && pt_vsa100_lfb_stalled(other) && !pt_vsa100_lfb_stalled(v))
            return PT_VSA_WAIT;
        other = other && !p->f->call && p->f == &v->fifo[0] ? other : NULL;
        if (other)
            other->shared_n = other->shared_at = 0;
    }
    for (unsigned k = 0; k < n;) {
        unsigned m = n - k < 1024 ? n - k : 1024;
        for (unsigned i = 0; i < m; i++)
            w[i] = get(p, 2 + k + i);
        if (!v->fifo_dry) {
            v->fifo_dispatch = 1;
            v->exec_lead = other != NULL;
            int rc = pt_vsa100_fifo_download(v, a + 4 * k, w, m);
            v->exec_lead = 0;
            v->fifo_dispatch = 0;
            if (rc != PT_VSA_OK)
                return rc;
            if (other) {
                other->fifo_dispatch = 1;
                other->exec_follow = 1;
                int theirs = pt_vsa100_fifo_download(other, a + 4 * k, w, m);
                other->exec_follow = 0;
                other->fifo_dispatch = 0;
                if (theirs != PT_VSA_OK) {
                    static unsigned shown;
                    if (shown++ < 8)
                        fprintf(stderr, "voodoo5 pair: the slave refused the master's download at %x (%d)\n",
                                a + 4 * k, theirs);
                }
            }
        }
        p->issued += m;
        p->f->progress += m;
        k += m;
    }
    return PT_VSA_OK;
}
static unsigned regaddr(unsigned ident) {
    if (ident & 0x800)
        return 0x100000 + (ident & 0xff) * 4;
    return 0x200000 + (ident & 0x7ff) * 4;
}
/* The setup registers a packet-3 vertex carries, in order, by its header's mask: X and Y, then the colours, Z, W and
 * the texture coordinates asked for. */
static unsigned vertex_regs(uint32_t h, unsigned *regs) {
    unsigned n = 0, mask = h >> 10;
    regs[n++] = 0x264;
    regs[n++] = 0x268;
    if (h & (1u << 28)) {
        if (mask & 3)
            regs[n++] = 0x26c;
    } else {
        if (mask & 1) {
            regs[n++] = 0x270;
            regs[n++] = 0x274;
            regs[n++] = 0x278;
        }
        if (mask & 2)
            regs[n++] = 0x27c;
    }
    if (mask & 4)
        regs[n++] = 0x280;
    if (mask & 8)
        regs[n++] = 0x284;
    if (mask & 16)
        regs[n++] = 0x288;
    if (mask & 32) {
        regs[n++] = 0x28c;
        regs[n++] = 0x290;
    }
    if (mask & 64)
        regs[n++] = 0x294;
    if (mask & 128) {
        regs[n++] = 0x298;
        regs[n++] = 0x29c;
    }
    return n;
}
/* A zero size is an invalid header. Validate before any device side effects. Packet 3: bits 18-21 are parameter-mask
 * bits with no register here, refused; bits 22-27 are the setup mode (Glide's SSTCP_PKT3_SMODE), of which bits 22-25
 * reach sSetupMode and bits 26-27 are taken and dropped - 3dfx's OpenGL quads set bit 26. */
static unsigned packet_words(uint32_t h) {
    unsigned op = (h >> 3) & 7, count, regs[16];
    switch (h & 7) {
    case 0:
        return op > 4 || (h >> 29) ? 0 : 1 + (op == 4);
    case 1:
        return h >> 16 ? 1 + (h >> 16) : 0;
    case 2:
        return h >> 3 ? 1 + (unsigned)__builtin_popcount(h >> 3) : 0;
    case 3:
        count = (h >> 6) & 15;
        return !count || op > 2 || (h & 0x003c0000u) ? 0 : 1 + count * vertex_regs(h, regs) + (h >> 29);
    case 4:
        count = (h >> 15) & 0x3fff;
        return count ? 1 + (unsigned)__builtin_popcount(count) + (h >> 29) : 0;
    case 5:
        count = (h >> 3) & 0x7ffff;
        return count ? 2 + count : 0;
    case 6:
        return 5;
    default:
        return 0;
    }
}

/* One command packet (Napalm chapter 15): type 0 no-op, jump, call and return; 1 consecutive register writes; 2 2D
 * registers by mask; 3 vertices; 4 registers by mask from a base; 5 writes into memory. *next: where the FIFO reads on
 * - a jump's, call's or return's target. */
static int execute(Packet *p, unsigned *next) {
    uint32_t h = p->h;
    unsigned type = h & 7, id = (h >> 3) & 0xfff, op = id & 7, k = 1;
    int rc;
    if (type == 0) {
        unsigned target = (h >> 4) & PTRMASK;
        if (op == 0)
            return PT_VSA_OK;
        if (op == 2) {
            if (!p->f->call)
                return PT_VSA_REJECT;
            p->f->call = 0;
            *next = p->f->ret;
            return PT_VSA_OK;
        }
        if (op == 4 || target >= PT_VSA_RAM)
            return PT_VSA_REJECT;
        if (op == 1) {
            if (p->f->call)
                return PT_VSA_REJECT;
            p->f->call = 1;
            p->f->ret = *next;
        } else if (!p->f->call && (target < base(p->r) || target - base(p->r) >= capacity(p->r))) {
            return PT_VSA_REJECT;
        }
        *next = target;
        return PT_VSA_OK;
    }
    if (type == 1) {
        for (; k < p->count; k++) {
            rc = send(p, 0, regaddr(id), 4, get(p, k));
            if (rc != PT_VSA_OK)
                return rc;
            if (h & 0x8000)
                id = (id & 0xf00) | ((id + 1) & 255);
        }
    } else if (type == 2 || type == 4) {
        unsigned mask = type == 2 ? h >> 3 : (h >> 15) & 0x3fff;
        unsigned address = type == 2 ? 0x100008 : regaddr(id);
        for (; mask; mask >>= 1, address += 4)
            if (mask & 1) {
                rc = send(p, 0, address, 4, get(p, k++));
                if (rc != PT_VSA_OK)
                    return rc;
            }
    } else if (type == 3) {
        unsigned regs[16], n = vertex_regs(h, regs), vertices = (h >> 6) & 15;
        rc = send(p, 0, 0x200260, 4, ((h >> 10) & 255) | ((h >> 6) & 0xf0000));
        if (rc != PT_VSA_OK)
            return rc;
        for (unsigned j = 0; j < vertices; j++) {
            for (unsigned i = 0; i < n; i++) {
                rc = send(p, 0, 0x200000 + regs[i], 4, get(p, k++));
                if (rc != PT_VSA_OK)
                    return rc;
            }
            unsigned begin = op == 0 ? j % 3 == 0 : op == 1 && j == 0;
            rc = send(p, 0, begin ? 0x2002a4 : 0x2002a0, 4, 0);
            if (rc != PT_VSA_OK)
                return rc;
        }
    } else if (type == 5) {
        const unsigned origin[] = {0, 0xc00000, 0x1000000, 0x600000};
        const unsigned bound[] = {0x8000000, 0x400000, 0x1000000, 0x7a00000};
        unsigned space = h >> 30, a = get(p, 1), n = p->count - 2, bar = space == 0;
        /* 3dfx's driver writes the 64 MiB texture port at 0x3a00000 + offset, and the texels of a large map (tbig)
         * also at the offset alone, 0xa00000 up: 0xa80000 continues the downloads at offset 0xa80000 - LOD 3, counted
         * from LOD 0 (vsa100_texture.c) - that came before it as 0x4480000. Refused, the FIFO faulted; read as offset
         * 0x80000, the texels went into LOD 0. */
        if (space == 3 && a >= 0xa00000 && a < 0x1000000)
            a += 0x3a00000;
        if ((a & 3) || a >= bound[space] || n > (bound[space] - a) / 4)
            return PT_VSA_REJECT;
        a += origin[space];
        if (space == 3 && !((a >= 0x600000 && a + 4 * n <= 0xa00000) || a >= 0x4000000))
            return PT_VSA_REJECT;
        if (space == 3 && !((h >> 22) & 0xff) && !p->f->progress)
            return download(p, a);
        for (k = 2; k < p->count; k++, a += 4) {
            uint32_t data = get(p, k);
            unsigned disable = (h >> (k == 2 ? 26 : 22)) & 15;
            if (!disable) {
                rc = send(p, bar, a, 4, data);
                if (rc != PT_VSA_OK)
                    return rc;
            } else
                for (unsigned j = 0; j < 4; j++)
                    if (!(disable & (1u << j))) {
                        rc = send(p, bar, a + j, 1, data >> (8 * j));
                        if (rc != PT_VSA_OK)
                            return rc;
                    }
        }
    } else
        return PT_VSA_REJECT; /* Packet 6 requires a system AGP bus transaction. */
    return PT_VSA_OK;
}

/* The next packet of FIFO id, if it is complete: executed, its words consumed, the read pointer and depth moved. 0:
 * nothing to run, or a WAIT to retry. */
static int step(PtVsa100 *v, unsigned id) {
    uint32_t *r = bank(v, id);
    PtVsaFifo *f = &v->fifo[id];
    if (!local(r) || f->fault || (!r[DEPTH] && !f->call))
        return 0;
    Packet p = {.v = v, .r = r, .f = f, .ptr = r[RP]};
    unsigned sub = f->call, cap = capacity(r), start = base(r);
    if (r[RPH] || (p.ptr & 3) || p.ptr > PT_VSA_RAM - 4 || (!sub && (p.ptr < start || p.ptr - start >= cap)))
        goto invalid;
    p.h = get(&p, 0);
    p.count = packet_words(p.h);
    if (!p.count || (!sub && p.count > cap / 4) || (sub && p.count > (PT_VSA_RAM - p.ptr) / 4))
        goto invalid;
    if (!sub && p.count > r[DEPTH])
        return 0;
    unsigned next = sub ? p.ptr + 4 * p.count : ahead(r, p.ptr, 4 * p.count);
    int rc = execute(&p, &next);
    if (rc == PT_VSA_WAIT)
        return 0;
    if (rc != PT_VSA_OK)
        goto invalid;
    f->progress = 0;
    v->fifo_words += p.count;
    if (!sub && counted(r))
        for (unsigned i = 0; i < p.count; i++) /* run: free for the next lap */
            pt_vsa100_view_store(v, ahead(r, p.ptr, 4 * i), pt_vsa100_fifo_mark(ahead(r, p.ptr, 4 * i)));
    if (!sub)
        r[DEPTH] -= p.count;
    /* A JMP that was the last word counted: the counting goes on where the reader does. The words after the JMP are
     * never the stream's; left at them, aMin took the next lap for the rest of this one when the guest had written a
     * whole lap past the JMP before a harvest, and those words were counted twice. */
    if (!sub && counted(r) && !r[DEPTH] && !r[HOLES] && (p.h & 0x3f) == 0x18 &&
        (r[MIN] == start + cap ? start : r[MIN]) == ahead(r, p.ptr, 4))
        r[MIN] = r[MAX] = next;
    r[RP] = next;
    f->ready = 0;
    if (r[DEPTH] || f->call)
        ready(v, id);
    return 1;
invalid:
    f->fault = 1;
    fprintf(stderr, "voodoo5 chip %u fifo %u fault (min %x max %x depth %u holes %u): at %05x header %08x words %u:",
            v->raster.chip_id, id, r[MIN], r[MAX], r[DEPTH], r[HOLES], p.ptr, p.h, p.count);
    for (unsigned i = 1; i < p.count && i < 24; i++)
        fprintf(stderr, " %08x", get(&p, i));
    fputc('\n', stderr);
    pt_vsa100_reject(v, PT_VSA_CMD, p.ptr, 0);
    return 0;
}

unsigned pt_vsa100_fifo_service(PtVsa100 *v, unsigned budget) {
    unsigned done = 0;
    while (done < budget) {
        unsigned first = v->fifo[1].ready && (!v->fifo[0].ready || v->fifo[1].ready < v->fifo[0].ready);
        if (!step(v, first) && !step(v, 1 - first))
            break;
        ++done;
    }
    return done;
}
