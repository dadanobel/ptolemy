/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Batches of triangles for the GPU path (pt_vsa100_gpu.h): what goes into a batch, when it is drawn, and the copies
 * between the card's tiled or linear buffers and the linear ones the batch is drawn into. Texels are read from the
 * card's memory when the batch is drawn: a write to them by the guest has the batch drawn first, and so has a
 * triangle whose texels an earlier triangle of the batch drew over. */
#include "pt_vsa100_gpu.h"
#include "vsa100_pixel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The shader reads the records as they lie in the model's memory (vsa100_metal.metal asserts the same sizes). */
_Static_assert(sizeof(PtVsaTri) == 328 && sizeof(PtVsaState) == 412 && sizeof(PtVsaTmuTable) == 1120 &&
                       PT_VSA_MEM_BYTES + 0u == PT_VSA_RAM + 0u,
               "the records of a batch and the card's memory are shared with the GPU");
typedef struct {
    uint32_t base, stride; /* the registers */
    uint32_t sli; /* sliCtrl: in SLI the chip keeps its own bands of rows, row y at its line about y / 2 (line_of) */
    /* A buffer of a batch drawn for both chips of an SLI pair: the rows the chip does not keep are the other's, in
     * its memory at the same lines (its sliCtrl other_sli: the bands the master leaves). NULL: none. */
    PtVsa100 *other;
    uint32_t other_sli;
    unsigned width, rows; /* the pixels a row holds before it runs into the next, the rows inside the memory */
    unsigned used, lo, hi; /* by the batch: the bytes of the memory its pixels lie in */
    PtVsaBox box; /* the pixels of the triangles that use the buffer: columns and buffer rows */
} Buffer;
typedef struct {
    uint32_t lo, hi; /* the bytes of the memory the texels of a unit lie in; hi 0: none */
} Texels;
struct PtVsaGpu {
    PtVsaGpuBackend backend;
    PtVsaTri tri[PT_VSA_BATCH_TRIS];
    PtVsaState state[PT_VSA_BATCH_STATES];
    PtVsaTmuTable table[PT_VSA_BATCH_TABLES];
    Texels texels[PT_VSA_BATCH_STATES][2], all; /* of each state's units; all of them */
    unsigned tris, states, tables, bytes;
    unsigned turns; /* a triangle of the batch steps the stipple register: its value is not known before the draw */
    unsigned open; /* only fills of the aux buffer so far: the colour buffer is the next record's */
    PtVsaBox box; /* all the pixels of the batch */
    /* colour, aux; and those of AA's second pass (at the secondary bases, the same strides). A batch with triangles
     * of the second pass is drawn as two: its first-pass triangles into the first pair, then its second-pass ones
     * into the second - the passes write apart (else the walk draws them), so only the order inside a pass counts. */
    Buffer buffer[4];
    unsigned seconds; /* triangles of the second pass */
    PtVsaTri split[PT_VSA_BATCH_TRIS]; /* the triangles by pass, for the drawing */
    void *own[PT_VSA_SLOTS]; /* the linear memory when the backend has none */
    size_t own_bytes;
    PtVsaGpuStats stats;
    uint32_t partner_sli; /* the slave's sliCtrl in the triangle drawn for both (pt_vsa_gpu_triangle, describe) */
    /* Residency (the CPU's walk and a backend that submits; one that draws and returns, as the tests' with failures,
     * keeps the copies in and out of every batch): the linear copies keep the buffers' pixels from batch to batch -
     * res[k] holds the layout and box of the buffer copy k holds, newer than the card's memory - and give them back
     * where anything but a batch reads or writes their bytes (give_back), or at the next point where anything but a
     * batch reads or writes the memory (gpu_sync). Unreal's flyby waited on the GPU in a fifth of its vCPU time for
     * batches ended only because they were full (b6-031a sample). A copy is a buffer's whatever its part in a batch:
     * both colour buffers of a double-buffered frame and the depth stay copies over the swaps - else the GPU was
     * waited for and all three copied back and in once a frame, when the colour buffer changed. */
    int resident; /* the copies are made, `slots` of them, res_width x res_rows words of res_bytes */
    unsigned slots; /* copies */
    void *scratch; /* the target of a buffer a batch does not use; NULL: a copy the other buffer is not drawn into */
    Buffer res[PT_VSA_SLOTS];
    unsigned res_width, res_rows, res_bytes;
    void *surface[PT_VSA_SLOTS];
    unsigned pending; /* batches submitted and not waited for */
    uint64_t started; /* batches submitted, ever */
    struct {
        uint64_t seq; /* `started` when it was submitted */
        unsigned n;
        Texels t[2 * PT_VSA_BATCH_STATES];
    } ring[PT_VSA_DEPTH]; /* the texels of the batches submitted last, per state */
    uint64_t drawn[PT_VSA_SLOTS]; /* of the copies: `started` when a batch drawing into it was submitted */
    unsigned idle_target; /* free copies they draw into for a buffer they do not use */
    struct {
        uint32_t base, stride, sli;
        PtVsaBox box;
    } seen[2 * PT_VSA_SLOTS]; /* the boxes of copies given back, the latest first */
    unsigned flight_turns; /* a triangle of the batches since the sync steps the stipple register */
    Texels flight; /* the texels they read */
    uint32_t add[PT_VSA_ADDS]; /* their counters */
};
static int holds_rows_of(const struct PtVsaGpu *g, const PtVsa100 *other);
static int resides(const struct PtVsaGpu *g) {
    return !g->backend.draw || g->backend.submit;
}

/* The chip's line of buffer row y (pt_vsa_addr's): in SLI its own rows only, packed. A copy holds the buffer by its
 * rows; only the rows the chip keeps go between it and the memory (transfer_box), and the pipeline draws no other. */
static unsigned line_of(uint32_t sli, unsigned y) {
    if (!(sli & (1u << 26)))
        return y;
    unsigned m = (sli >> 24) & 3, scan = (sli >> 16) & 255;
    return ((y >> m) & ~scan) + (y & scan);
}
static int laid_alike(const Buffer *a, const Buffer *b) {
    return a->base == b->base && a->stride == b->stride && a->sli == b->sli && a->other == b->other &&
           a->other_sli == b->other_sli;
}
/* A register pair as a buffer: its width in pixels and the rows that lie wholly inside the memory. */
static void describe(Buffer *b, PtVsa100 *v, uint32_t base, uint32_t stride, uint32_t sli, unsigned n) {
    uint32_t at = base & 0x3fffff0, left = PT_VSA_RAM - at;
    PtVsa100 *other = (sli & PT_VSA_SLI_SHARED) ? v->sli_follow : NULL;
    sli = sli & (1u << 26) ? sli & ~(PT_VSA_SLI_SHARED | PT_VSA_SLI_TWIN) : 0;
    *b = (Buffer){.base = base, .stride = stride, .sli = sli, .other = other,
                  .other_sli = other && v->gpu ? v->gpu->partner_sli : 0};
    if (stride & 0x8000) {
        unsigned tiles = stride & 127;
        b->width = tiles * 128 / n;
        b->rows = tiles ? left / (tiles * 4096) * 32 : 0;
    } else {
        unsigned pitch = stride & 0x3ff0;
        b->width = pitch / n;
        b->rows = pitch && left >= b->width * n ? (left - b->width * n) / pitch + 1 : 0;
    }
    if (sli) { /* the rows of the buffer whose lines are inside */
        unsigned lines = b->rows;
        b->rows = lines << ((sli >> 24) & 3);
        while (b->rows && line_of(sli, b->rows - 1) >= lines)
            b->rows--;
    }
    if (b->rows > 4096)
        b->rows = 4096;
}
/* The smallest box holding both. */
static PtVsaBox join(PtVsaBox a, PtVsaBox b) {
    a.x0 = b.x0 < a.x0 ? b.x0 : a.x0;
    a.y0 = b.y0 < a.y0 ? b.y0 : a.y0;
    a.x1 = b.x1 > a.x1 ? b.x1 : a.x1;
    a.y1 = b.y1 > a.y1 ? b.y1 : a.y1;
    return a;
}
/* A box more of buffer b in the batch: the box grows, and the bytes it spans in memory (whole tile rows when tiled)
 * with it. */
static void include(Buffer *b, PtVsaBox box, unsigned n) {
    b->box = b->used ? join(b->box, box) : box;
    b->used = 1;
    /* the bytes from the first row of the box (of its tiles) to the end of the last */
    unsigned at = b->base & 0x3fffff0, y0 = line_of(b->sli, (unsigned)b->box.y0),
             y1 = line_of(b->sli, (unsigned)b->box.y1);
    if (b->stride & 0x8000) {
        unsigned band = (b->stride & 127) * 4096;
        b->lo = at + y0 / 32 * band;
        b->hi = at + (y1 / 32 + 1) * band;
    } else {
        b->lo = at + y0 * (b->stride & 0x3ff0);
        b->hi = at + y1 * (b->stride & 0x3ff0) + b->width * n;
    }
}
/* The pixels of a box of a buffer between the card's memory and the linear copy, a run inside a tile at a time. */
static void transfer_box(PtVsa100 *v, const Buffer *b, PtVsaBox box, unsigned n, uint8_t *linear, unsigned width,
                         int to_card) {
    for (int y = box.y0; y <= box.y1; y++) {
        int mine = pt_vsa_owns_line(b->sli, y), theirs = b->other && pt_vsa_owns_line(b->other_sli, y);
        uint8_t *ram = mine ? v->ram : theirs ? b->other->ram : NULL;
        uint8_t *also = mine && theirs && to_card ? b->other->ram : NULL; /* twins: the same row in both memories */
        uint32_t sli = mine ? b->sli : b->other_sli;
        for (int x = box.x0; x <= box.x1 && ram;) {
            unsigned at = 0, run = (unsigned)(box.x1 - x + 1);
            pt_vsa_addr(b->base, b->stride, n, sli, x, y, &at);
            if (b->stride & 0x8000) {
                unsigned room = (128 - (unsigned)x * n % 128) / n;
                run = run < room ? run : room;
            }
            uint8_t *copy = linear + ((size_t)y * width + (unsigned)x) * n;
            if (to_card) {
                memcpy(ram + at, copy, run * n);
                if (also)
                    memcpy(also + at, copy, run * n);
            } else
                memcpy(copy, ram + at, run * n);
            x += (int)run;
        }
    }
}
static void transfer(PtVsa100 *v, const Buffer *b, unsigned n, uint8_t *linear, unsigned width, int to_card) {
    transfer_box(v, b, b->box, n, linear, width, to_card);
}
void pt_vsa100_batch_run(PtVsaBatch *b) {
    for (unsigned i = 0; i < b->tris; i++) {
        const PtVsaTri *t = &b->tri[i];
        const PtVsaState *s = &b->state[t->state];
        PtVsaBox box = pt_vsa_tri_rows(t, s);
        for (int y = box.y0; y <= box.y1; y++)
            for (int x = box.x0; x <= box.x1; x++) {
                size_t at = (size_t)y * b->width + (unsigned)x;
                uint32_t color, aux;
                if (b->bytes == 4) {
                    color = ((uint32_t *)b->color)[at];
                    aux = ((uint32_t *)b->aux)[at];
                } else {
                    color = ((uint16_t *)b->color)[at];
                    aux = ((uint16_t *)b->aux)[at];
                }
                PtVsaPixel p = pt_vsa_pipe_surface(t, s, b->table, b->ram, x, y, color, aux);
                if (b->bytes == 4) {
                    ((uint32_t *)b->color)[at] = p.color;
                    ((uint32_t *)b->aux)[at] = p.aux;
                } else {
                    ((uint16_t *)b->color)[at] = (uint16_t)p.color;
                    ((uint16_t *)b->aux)[at] = (uint16_t)p.aux;
                }
                /* the master's rows, the slave's (pt_vsa_partner_row), or both chips' (twins); pixels in: each chip
                 * counts every row's, its own or not (the walk counts them before the row test) */
                unsigned partner = pt_vsa_partner_row(s->sli, y), twin = !!(s->sli & PT_VSA_SLI_TWIN);
                for (unsigned k = 0; k < 6; k++) {
                    unsigned hit = !!(p.flags & (PT_VSA_PX_CHROMA_FAIL << k));
                    unsigned both = twin || (k == PT_VSA_ADD_IN && (s->sli & PT_VSA_SLI_SHARED));
                    b->add[k] += hit && (!partner || both);
                    b->add[k + PT_VSA_ADD_PARTNER] += hit && (partner || both);
                }
                b->add[PT_VSA_ADD_STIPPLE] += (p.flags & PT_VSA_PX_ADVANCE) && (!partner || twin);
                b->add[PT_VSA_ADD_PARTNER_STIPPLE] += (p.flags & PT_VSA_PX_ADVANCE) && (partner || twin);
            }
    }
}
/* The counters and the stipple steps of drawn batches into the registers. */
static void counters(PtVsa100 *v, const uint32_t *add) {
    static const unsigned counter[] = {CHROMA_FAIL, DEPTH_FAIL, ALPHA_FAIL, PIX_OUT, ST_FAIL, PIX_IN};
    for (unsigned c = 0; c < 2; c++) { /* the master's rows; the slave's of batches drawn for both (sli_follow) */
        PtVsa100 *to = c ? v->sli_follow : v;
        if (!to)
            break;
        for (unsigned i = 0; i < 6; i++)
            to->r3[counter[i]] = (to->r3[counter[i]] + add[i + c * PT_VSA_ADD_PARTNER]) & 0xffffff;
        unsigned turn = add[PT_VSA_ADD_STIPPLE + c] & 31;
        to->r3[STIPPLE] = to->r3[STIPPLE] << turn | (turn ? to->r3[STIPPLE] >> (32 - turn) : 0);
    }
}
/* The batches submitted done, their counters added up. */
static void settle(struct PtVsaGpu *g) {
    if (!g->pending)
        return;
    uint32_t add[PT_VSA_ADDS] = {0};
    if (!g->backend.wait(g->backend.ctx, add)) {
        static unsigned shown;
        if (shown++ < 4)
            fprintf(stderr, "voodoo5 gpu: a submitted batch failed: its pixels and counters are lost\n");
    }
    for (unsigned k = 0; k < PT_VSA_ADDS; k++)
        g->add[k] += add[k];
    g->pending = 0;
    g->idle_target = 0;
}
/* The box of a copy given back, for its buffer's next copy (bring). */
static void remember(struct PtVsaGpu *g, const Buffer *r) {
    unsigned at = 0;
    while (at + 1 < 2 * PT_VSA_SLOTS &&
           (g->seen[at].base != r->base || g->seen[at].stride != r->stride || g->seen[at].sli != r->sli))
        at++;
    memmove(&g->seen[1], &g->seen[0], at * sizeof g->seen[0]);
    g->seen[0].base = r->base;
    g->seen[0].stride = r->stride;
    g->seen[0].sli = r->sli;
    g->seen[0].box = r->box;
}
/* The batches submitted done, their counters in the registers, and the copies that hold any of bytes lo..hi-1 of
 * the memory back in it; the others stay. */
static void give_back(PtVsa100 *v, struct PtVsaGpu *g, uint32_t lo, uint32_t hi) {
    settle(g);
    int reclaimed = 0, left = 0;
    for (unsigned k = 0; k < g->slots && g->resident; k++) {
        Buffer *r = &g->res[k];
        if (!r->used)
            continue;
        if (r->lo < hi && lo < r->hi) {
            if (!reclaimed++)
                pt_vsa100_view_reclaim(v); /* the card's memory changes under any granule over it */
            transfer(v, r, g->res_bytes, g->surface[k], g->res_width, 1);
            r->used = 0;
            remember(g, r);
        } else
            left = 1;
    }
    g->stats.give_backs += reclaimed != 0;
    g->resident = left;
    counters(v, g->add);
    memset(g->add, 0, sizeof g->add);
    g->flight = (Texels){0, 0};
    g->flight_turns = 0;
}
/* The same for all of them: the card's memory whole. */
static void gpu_sync(PtVsa100 *v, struct PtVsaGpu *g) {
    give_back(v, g, 0, UINT32_MAX);
}
/* The copies over bytes lo..hi-1 of the memory back in it once the batches that drew into them are done - not the ones
 * started since, which draw into other copies: the shown buffer is given back while the next frame is drawn. With a
 * backend that cannot wait for some of its batches, give_back. */
static void give_back_drawn(PtVsa100 *v, struct PtVsaGpu *g, uint32_t lo, uint32_t hi) {
    if (!g->pending || !g->backend.wait_upto) {
        give_back(v, g, lo, hi);
        return;
    }
    uint64_t last = 0;
    for (unsigned k = 0; k < g->slots && g->resident; k++) {
        const Buffer *r = &g->res[k];
        if (r->used && r->lo < hi && lo < r->hi && g->drawn[k] > last)
            last = g->drawn[k];
    }
    uint64_t keep = g->started - last;
    g->backend.wait_upto(g->backend.ctx, keep < g->pending ? (unsigned)keep : g->pending);
    int reclaimed = 0, left = 0;
    for (unsigned k = 0; k < g->slots && g->resident; k++) {
        Buffer *r = &g->res[k];
        if (!r->used)
            continue;
        if (r->lo < hi && lo < r->hi) {
            if (!reclaimed++)
                pt_vsa100_view_reclaim(v);
            transfer(v, r, g->res_bytes, g->surface[k], g->res_width, 1);
            r->used = 0;
            remember(g, r);
        } else
            left = 1;
    }
    g->stats.give_backs += reclaimed != 0;
    g->resident = left;
}
void pt_vsa100_gpu_sync(PtVsa100 *v) {
    if (v->sli_lead && holds_rows_of(v->sli_lead->gpu, v))
        pt_vsa100_gpu_sync(v->sli_lead);
    if (v->gpu && resides(v->gpu))
        gpu_sync(v, v->gpu);
}
static int meets(const Buffer *a, const Buffer *b) {
    return a->used && b->used && a->lo < b->hi && b->lo < a->hi;
}
/* The pixels of buffer i the batch draws that copy k does not hold yet - its box less the resident one, up to four
 * bands - from the card's memory, which the batches since the last sync have not written there. A GPU stores whole
 * tiles of what it draws, bands of the copy too: they are written once the batches submitted are done; so are the
 * pixels of a copy a submitted batch had for a buffer it did not use. */
static void bring(PtVsa100 *v, struct PtVsaGpu *g, unsigned i, unsigned k) {
    Buffer *b = &g->buffer[i], *r = &g->res[k];
    if (!r->used) {
        if (g->idle_target >> k & 1)
            settle(g);
        /* the box its last copy had too, when that lies inside the copy and over no other copy: a frame draws over
         * the buffer a box at a time, and the copy's growth by bands waited for the GPU once a batch */
        Buffer c = *b;
        for (unsigned q = 0; q < 2 * PT_VSA_SLOTS; q++)
            if (g->seen[q].box.x1 > 0 && g->seen[q].base == b->base && g->seen[q].stride == b->stride &&
                g->seen[q].sli == b->sli) {
                include(&c, g->seen[q].box, g->res_bytes);
                int fits = (unsigned)c.box.x1 < g->res_width && (unsigned)c.box.y1 < g->res_rows &&
                           (unsigned)c.box.x1 < c.width && (unsigned)c.box.y1 < c.rows;
                for (unsigned o = 0; o < g->slots && fits; o++)
                    fits = o == k || !meets(&c, &g->res[o]);
                /* nor over the other buffer of the pass, nor over the other pass's (AA: drawn after this one,
                 * not resident yet - submit would give this copy back for it, a wait for the GPU) */
                fits = fits && !meets(&c, &g->buffer[1 - i]) && !meets(&c, &g->buffer[2]) && !meets(&c, &g->buffer[3]);
                if (!fits)
                    c = *b;
                break;
            }
        transfer(v, &c, g->res_bytes, g->surface[k], g->res_width, 0);
        *r = c;
        return;
    }
    PtVsaBox o = r->box, u = join(o, b->box);
    PtVsaBox band[4] = {{u.x0, u.y0, u.x1, o.y0 - 1}, {u.x0, o.y1 + 1, u.x1, u.y1}, {u.x0, o.y0, o.x0 - 1, o.y1},
                        {o.x1 + 1, o.y0, u.x1, o.y1}};
    for (unsigned q = 0; q < 4; q++)
        if (band[q].x0 <= band[q].x1 && band[q].y0 <= band[q].y1) {
            settle(g);
            transfer_box(v, r, band[q], g->res_bytes, g->surface[k], g->res_width, 0);
        }
    include(r, b->box, g->res_bytes);
}
/* The copy that holds a buffer laid out so; -1: none. */
static int slot_of(const struct PtVsaGpu *g, const Buffer *b) {
    for (unsigned k = 0; k < g->slots && g->resident; k++)
        if (g->res[k].used && laid_alike(&g->res[k], b))
            return (int)k;
    return -1;
}
/* The batch drawn into the resident copies: on the CPU at once, or submitted to the backend and waited for at the next
 * sync. A copy laid out otherwise over the batch's pixels goes back to the memory first; a batch that needs larger
 * copies, or more than there are free, syncs first. */
static void submit(PtVsa100 *v, struct PtVsaGpu *g, PtVsaBatch *batch) {
    for (unsigned i = 0; i < 2; i++)
        for (unsigned k = 0; k < g->slots && g->resident; k++) {
            const Buffer *b = &g->buffer[i], *r = &g->res[k];
            if (meets(b, r) && !laid_alike(b, r)) {
                g->stats.relaid++;
                give_back(v, g, r->lo, r->hi);
            }
        }
    if (g->resident && (batch->width != g->res_width || batch->bytes != g->res_bytes || batch->rows > g->res_rows))
        gpu_sync(v, g);
    int at[2] = {-1, -1};
    unsigned need = 0, room = 0;
    for (unsigned i = 0; i < 2; i++)
        if (g->buffer[i].used) {
            at[i] = slot_of(g, &g->buffer[i]);
            if (i && at[1] == at[0])
                at[1] = -1; /* both buffers in the same bytes: a copy each, as the batch has */
            need += at[i] < 0;
        }
    for (unsigned k = 0; k < g->slots && g->resident; k++)
        room += !g->res[k].used;
    if (g->resident && room < need) {
        gpu_sync(v, g);
        at[0] = at[1] = -1;
    }
    if (!g->resident) {
        void *mem[PT_VSA_SLOTS] = {NULL};
        unsigned n = g->backend.submit && !g->backend.slots ? 2 : PT_VSA_SLOTS;
        int made;
        /* rows to spare: a frame's batches reach lower and lower, and larger copies would sync them */
        batch->rows = batch->rows < 1024 ? 1024 : batch->rows;
        if (g->backend.slots)
            made = g->backend.slots(g->backend.ctx, batch->width, batch->rows, batch->bytes, n, mem);
        else if (g->backend.submit)
            made = g->backend.surfaces(g->backend.ctx, batch->width, batch->rows, batch->bytes, &mem[0], &mem[1]);
        else {
            size_t want = (size_t)batch->width * batch->rows * batch->bytes;
            if (want > g->own_bytes) {
                g->own_bytes = want;
                for (unsigned k = 0; k < n; k++) {
                    free(g->own[k]);
                    g->own[k] = malloc(want);
                    g->own_bytes = g->own[k] ? g->own_bytes : 0;
                }
            }
            made = g->own_bytes != 0;
            memcpy(mem, g->own, sizeof mem);
        }
        for (unsigned k = 0; k < n; k++)
            made = made && mem[k];
        if (!made)
            return; /* without memory the batch is lost: there is nowhere to draw it */
        memcpy(g->surface, mem, sizeof mem);
        g->slots = n > 2 ? n - 1 : n;
        g->scratch = n > 2 ? mem[n - 1] : NULL;
        g->res_width = batch->width;
        g->res_rows = batch->rows;
        g->res_bytes = batch->bytes;
        for (unsigned k = 0; k < PT_VSA_SLOTS; k++)
            g->res[k].used = 0;
        g->resident = 1;
    }
    /* a free copy for each buffer that has none */
    for (unsigned i = 0; i < 2; i++)
        for (unsigned k = 0; k < g->slots && g->buffer[i].used && at[i] < 0; k++)
            if (!g->res[k].used && (int)k != at[1 - i])
                at[i] = (int)k;
    for (unsigned i = 0; i < 2; i++)
        if (g->buffer[i].used)
            bring(v, g, i, (unsigned)at[i]);
    /* A buffer the batch does not use still has a target: the scratch memory, or without one a copy the other buffer
     * is not drawn into, a resident one first - the batch writes back the words it reads there - else a free one,
     * which a later bring waits for. A batch that uses neither (AA's second pass with its writes masked: its pixels
     * still count) gives the aux buffer such a target too, the scratch memory being one for both. */
    for (unsigned i = 0; i < 2; i++)
        for (unsigned pass = 0; pass < 2 && at[i] < 0 && (!g->scratch || (i && at[0] < 0)); pass++)
            for (unsigned k = 0; k < g->slots && at[i] < 0; k++)
                if ((int)k != at[1 - i] && (pass || g->res[k].used)) {
                    at[i] = (int)k;
                    g->idle_target |= (g->res[k].used ? 0u : 1u) << k;
                }
    batch->color = at[0] < 0 ? g->scratch : g->surface[at[0]];
    batch->aux = at[1] < 0 ? g->scratch : g->surface[at[1]];
    batch->width = g->res_width;
    batch->rows = g->res_rows;
    g->flight_turns |= g->turns; /* the steps reach the register at the sync */
    if (g->backend.submit && g->backend.submit(g->backend.ctx, batch)) {
        g->pending++;
        g->started++;
        __typeof__(g->ring[0]) *rb = &g->ring[g->started % PT_VSA_DEPTH];
        rb->seq = g->started;
        rb->n = 0;
        for (unsigned k = 0; k < g->states; k++)
            for (unsigned u = 0; u < 2; u++)
                if (g->texels[k][u].hi)
                    rb->t[rb->n++] = g->texels[k][u];
        for (unsigned k = 0; k < g->slots; k++)
            if (batch->color == g->surface[k] || batch->aux == g->surface[k])
                g->drawn[k] = g->started;
        g->flight.lo = g->flight.hi && g->flight.lo < g->all.lo ? g->flight.lo : g->all.lo;
        g->flight.hi = g->flight.hi > g->all.hi ? g->flight.hi : g->all.hi;
        return;
    }
    settle(g); /* a backend that refused the batch: the batches before it first, then this one on the CPU */
    pt_vsa100_batch_run(batch);
    g->stats.cpu_batches++;
    for (unsigned k = 0; k < PT_VSA_ADDS; k++)
        g->add[k] += batch->add[k];
}
/* A backend that draws and returns: the copies in and out of the card's memory around every batch. */
static void draw_now(PtVsa100 *v, struct PtVsaGpu *g, PtVsaBatch *batch) {
    Buffer *c = &g->buffer[0], *a = &g->buffer[1];
    if (!g->backend.surfaces(g->backend.ctx, batch->width, batch->rows, batch->bytes, &batch->color, &batch->aux))
        return; /* without memory the batch is lost: there is nowhere to draw it */
    pt_vsa100_view_reclaim(v); /* the batch writes the card's memory: granules over it would go stale */
    if (c->used)
        transfer(v, c, g->bytes, batch->color, batch->width, 0);
    if (a->used)
        transfer(v, a, g->bytes, batch->aux, batch->width, 0);
    if (!g->backend.draw(g->backend.ctx, batch)) { /* a draw that failed may have left some of its pixels */
        if (c->used)
            transfer(v, c, g->bytes, batch->color, batch->width, 0);
        if (a->used)
            transfer(v, a, g->bytes, batch->aux, batch->width, 0);
        memset(batch->add, 0, sizeof batch->add);
        pt_vsa100_batch_run(batch);
        g->stats.cpu_batches++;
    }
    if (c->used)
        transfer(v, c, g->bytes, batch->color, batch->width, 1);
    if (a->used)
        transfer(v, a, g->bytes, batch->aux, batch->width, 1);
    counters(v, batch->add);
}
void pt_vsa100_gpu_flush(PtVsa100 *v) {
    pt_vsa100_gpu_flush_for(v, PT_VSA_FLUSH_OTHER);
}
/* The open batch drawn; but for a full batch and a swap (the display syncs at its period, vsa_present), the memory and
 * the counters whole again. */
/* The triangles of one pass of the open batch drawn into the pair of buffers in buffer[0] and [1]. */
static void draw_pass(PtVsa100 *v, struct PtVsaGpu *g, const PtVsaTri *tri, unsigned tris) {
    Buffer *c = &g->buffer[0], *a = &g->buffer[1];
    PtVsaBatch batch = {.tri = tri,
                        .state = g->state,
                        .table = g->table,
                        .ram = v->ram,
                        .tris = tris,
                        .states = g->states,
                        .tables = g->tables,
                        .bytes = g->bytes};
        /* as wide as the buffers the batch uses, so that the width stays the same from batch to batch */
    batch.width = c->used && c->width > batch.width ? c->width : batch.width;
    batch.width = a->used && a->width > batch.width ? a->width : batch.width;
    batch.width = ((batch.width ? batch.width : (unsigned)g->box.x1 + 1) + 63) & ~63u;
    batch.rows = ((unsigned)g->box.y1 + 64) & ~63u;
    if (resides(g)) {
        pt_vsa100_view_reclaim(v); /* granules over the batch's pixels: the guest is to ask for them (touch) */
        submit(v, g, &batch);
    } else
        draw_now(v, g, &batch);
}
static void draw_open(PtVsa100 *v, struct PtVsaGpu *g, unsigned why) {
    if (g->tris) {
        g->stats.flushes[why < PT_VSA_FLUSH_REASONS ? why : PT_VSA_FLUSH_OTHER]++;
        uint64_t on_cpu = g->stats.cpu_batches;
        if (!g->seconds)
            draw_pass(v, g, g->tri, g->tris);
        else {
            unsigned first = 0, second = g->tris - g->seconds;
            for (unsigned i = 0; i < g->tris; i++)
                g->split[g->tri[i].flags & PT_VSA_TRI_SECONDARY ? second++ : first++] = g->tri[i];
            if (first)
                draw_pass(v, g, g->split, first);
            /* the pairs exchanged, not copied: buffer[2] and [3] are the other pass's buffers in either draw */
            for (unsigned k = 0; k < 2; k++) {
                Buffer t = g->buffer[k];
                g->buffer[k] = g->buffer[2 + k];
                g->buffer[2 + k] = t;
            }
            draw_pass(v, g, g->split + first, g->seconds);
            for (unsigned k = 0; k < 2; k++) {
                Buffer t = g->buffer[k];
                g->buffer[k] = g->buffer[2 + k];
                g->buffer[2 + k] = t;
            }
        }
        g->stats.batches++; /* one batch, drawn in two when AA's second pass is in it */
        if (g->stats.cpu_batches > on_cpu)
            g->stats.cpu_batches = on_cpu + 1;
        g->stats.triangles += g->tris;
        g->tris = g->states = g->tables = g->turns = g->seconds = 0;
        g->all = (Texels){0, 0};
        for (unsigned i = 0; i < 4; i++)
            g->buffer[i].used = 0;
    }
}
/* nopCMD's counter clear: the open batch submitted and the counts of every batch before it dropped where they come
 * back, their stipple steps kept - the guest's next pixels count from 0 with no wait for the GPU. A clear waited for
 * every batch in flight as a counter read does: an occlusion query clears at its start (Glide's grReset), and two
 * waits a query stall the frame. A backend that submits but cannot drop counts still waits. */
void pt_vsa100_gpu_clear_counts(PtVsa100 *v) {
    struct PtVsaGpu *g = v->gpu;
    if (!g)
        return;
    if (g->backend.submit && !g->backend.drop_counts) {
        pt_vsa100_gpu_flush_for(v, PT_VSA_FLUSH_NOP);
        return;
    }
    draw_open(v, g, PT_VSA_FLUSH_NOP);
    if (g->backend.submit)
        g->backend.drop_counts(g->backend.ctx);
    memset(g->add, 0, PT_VSA_ADD_STIPPLE * sizeof g->add[0]);
}
void pt_vsa100_gpu_flush_for(PtVsa100 *v, unsigned why) {
    /* a read of the slave's counters, a walk on it: the master's batches drawing its rows first */
    if (v->sli_lead && why != PT_VSA_FLUSH_FULL && why != PT_VSA_FLUSH_SWAP && holds_rows_of(v->sli_lead->gpu, v))
        pt_vsa100_gpu_flush_for(v->sli_lead, why);
    struct PtVsaGpu *g = v->gpu;
    if (!g)
        return;
    draw_open(v, g, why);
    if (resides(g) && why != PT_VSA_FLUSH_FULL && why != PT_VSA_FLUSH_SWAP)
        gpu_sync(v, g);
}
static int overlap(Texels t, uint32_t lo, uint32_t hi) {
    return lo < t.hi && hi > t.lo;
}
/* Whether bytes lo..hi-1 of the memory hold texels of the batch. */
static int sampled(const struct PtVsaGpu *g, uint32_t lo, uint32_t hi) {
    for (unsigned k = 0; k < g->states; k++)
        if (overlap(g->texels[k][0], lo, hi) || overlap(g->texels[k][1], lo, hi))
            return 1;
    return 0;
}
/* Whether no pixel of a textured triangle can be refused by the texture units - the walk on the CPU stops the
 * command stream at such a pixel - and the bytes of the memory each unit's texels lie in. */
static int texels(const PtVsaTri *t, const PtVsaState *s, Texels out[2]) {
    for (unsigned i = 0; i <= pt_vsa_tex_first(s); i++) {
        const PtVsaTmuState *u = &s->tmu[i];
        if (!pt_vsa_tex_usable(u))
            return 0;
        /* A W of 0 is refused: the same sign at the three vertices, 16 W there inside 64 bits. W is linear, so every pixel
         * the triangle covers (its centre at 16 x + 8 in 12.4, inside the triangle) has a W between the vertices': of
         * their sign, not 0, no wider. The corners of the box were asked before - outside the triangle a perspective
         * plane runs through 0, and UT's close walls and sky went to the walk (u758zzm8d3 C2: 12 535 triangles, 73 % of
         * the vCPU thread, 8 frames a second). */
        /* With preview_texels a texel the unit refuses is 0 on the GPU as in the walk: a triangle with W = 0 at a
         * vertex otherwise went to the CPU after the batch before it was waited for. */
        if ((u->mode & 1) && !s->preview_texels) {
            for (unsigned v = 0, negative = 0; v < 3; v++) {
                __int128 w = (__int128)t->plane[0][8 + 3 * i] * 16;
                w += (__int128)t->plane[1][8 + 3 * i] * (t->xy[2 * v] - 8 - 16 * t->ax);
                w += (__int128)t->plane[2][8 + 3 * i] * (t->xy[2 * v + 1] - 8 - 16 * t->ay);
                if (!w || w > INT64_MAX || w < INT64_MIN || (v && (w < 0) != negative))
                    return 0;
                negative = w < 0;
            }
        }
        /* every level the level of detail can choose, each whole inside the memory */
        PtVsaTexRange range = pt_vsa_tex_range(u->lod);
        uint64_t lo = PT_VSA_RAM, hi = 0;
        for (unsigned q = range.lo / 4; q <= range.hi / 4; q++) {
            unsigned l = pt_vsa_tex_stored(u->lod, q);
            unsigned rows = pt_vsa_tex_extent(u->mode, u->lod, l, 1), pitch = pt_vsa_tex_extent(u->mode, u->lod, l, 0);
            uint64_t from = u->level[l], to = from + (uint64_t)rows * pitch;
            if (u->base[0] & 1) { /* the tiles from the first byte of the rectangle to the last */
                uint64_t x = u->level[l] & 0xffff, y = u->level[l] >> 16, tiles = u->base[0] >> 25;
                uint64_t base = pt_vsa_tex_base(u, (u->lod & (1u << 24)) ? (l < 3 ? l : 3) : 0);
                from = base + ((y / 32) * tiles + x / 128) * 4096;
                to = base + (((y + rows - 1) / 32) * tiles + (x + pitch - 1) / 128 + 1) * 4096;
            }
            if (to > PT_VSA_RAM)
                return 0;
            lo = from < lo ? from : lo;
            hi = to > hi ? to : hi;
        }
        out[i] = (Texels){(uint32_t)lo, (uint32_t)hi};
    }
    return 1;
}
/* A format whose texels index the palette or an NCC table. */
static int tabled(uint32_t mode) {
    unsigned f = (mode >> 8) & 15;
    return !(mode >> 31) && (f == 1 || f == 5 || f == 6 || f == 9 || f == 14);
}
/* The batch's copy of this palette or NCC table; -1 when it has none yet. */
static int find(const struct PtVsaGpu *g, const PtVsaTmuTable *table) {
    for (unsigned k = g->tables; k-- > 0;)
        if (!memcmp(&g->table[k], table, sizeof *table))
            return (int)k;
    return -1;
}
/* The tables of a state's units into the batch, which has room for them, and their places into the state. */
static void tables(struct PtVsaGpu *g, const PtVsaTmuTable *const table[2], PtVsaState *s) {
    for (unsigned i = 0; i < 2; i++) {
        int k = table[i] ? find(g, table[i]) : 0;
        if (k < 0) {
            k = (int)g->tables++;
            g->table[k] = *table[i];
        }
        s->tmu[i].table = (uint32_t)k;
    }
}
void pt_vsa100_gpu_touch(PtVsa100 *v, uint32_t address, unsigned bytes) {
    pt_vsa100_gpu_touch_for(v, address, bytes, PT_VSA_FLUSH_TOUCH);
}
void pt_vsa100_gpu_touch_for(PtVsa100 *v, uint32_t address, unsigned bytes, unsigned why) {
    if (v->sli_lead && holds_rows_of(v->sli_lead->gpu, v)) /* its rows in the master's copies, at the same bytes */
        pt_vsa100_gpu_touch_for(v->sli_lead, address, bytes, why);
    struct PtVsaGpu *g = v->gpu;
    if (!g || (!g->tris && !g->resident && !g->pending))
        return;
    uint32_t end = address + bytes;
    for (unsigned i = 0; i < 4 && g->tris; i++)
        if (g->buffer[i].used && address < g->buffer[i].hi && end > g->buffer[i].lo) {
            pt_vsa100_gpu_flush_for(v, why);
            return;
        }
    if (g->tris && address < g->all.hi && end > g->all.lo && sampled(g, address, end)) {
        pt_vsa100_gpu_flush_for(v, why);
        return;
    }
    /* pixels the copies hold for the card's memory, texels submitted batches have still to read */
    if (g->pending && overlap(g->flight, address, end)) {
        unsigned depth = g->backend.wait_upto ? g->backend.depth : 0;
        if (!depth || depth > PT_VSA_DEPTH) {
            give_back(v, g, address, end); /* texels a submitted batch reads: all of them done first */
            return;
        }
        /* only the batches that may still be drawing, and of those the newest that reads these bytes */
        uint64_t newest = 0;
        for (unsigned i = 0; i < depth && i < g->pending; i++) {
            const __typeof__(g->ring[0]) *rb = &g->ring[(g->started - i) % PT_VSA_DEPTH];
            for (unsigned k = 0; rb->seq == g->started - i && k < rb->n && !newest; k++)
                if (overlap(rb->t[k], address, end))
                    newest = rb->seq;
            if (newest)
                break;
        }
        if (newest)
            g->backend.wait_upto(g->backend.ctx, (unsigned)(g->started - newest));
    }
    for (unsigned k = 0; k < g->slots && g->resident; k++)
        if (g->res[k].used && address < g->res[k].hi && end > g->res[k].lo) {
            give_back_drawn(v, g, address, end);
            return;
        }
}
/* The newest batch that draws bytes address..+bytes or reads texels there (0: none), an open batch over them started
 * first; 0 also where the backend cannot wait for some batches only. */
static uint64_t touch_need(PtVsa100 *v, uint32_t address, unsigned bytes) {
    struct PtVsaGpu *g = v->gpu;
    if (!g || !resides(g) || !g->backend.drawn_upto || !g->backend.wait_upto || !g->backend.depth ||
        g->backend.depth > PT_VSA_DEPTH)
        return 0;
    uint32_t end = address + bytes;
    int open = g->tris && address < g->all.hi && end > g->all.lo && sampled(g, address, end);
    for (unsigned i = 0; i < 4 && g->tris; i++)
        open |= g->buffer[i].used && address < g->buffer[i].hi && end > g->buffer[i].lo;
    if (open)
        draw_open(v, g, PT_VSA_FLUSH_TOUCH); /* started; its copies wait below like the others' */
    if (!g->pending)
        return 0;
    uint64_t need = 0; /* the newest batch to be done first */
    if (overlap(g->flight, address, end))
        for (unsigned i = 0; i < g->backend.depth && i < g->pending && !need; i++) {
            const __typeof__(g->ring[0]) *rb = &g->ring[(g->started - i) % PT_VSA_DEPTH];
            for (unsigned k = 0; rb->seq == g->started - i && k < rb->n && !need; k++)
                if (overlap(rb->t[k], address, end))
                    need = rb->seq;
        }
    for (unsigned k = 0; k < g->slots && g->resident; k++)
        if (g->res[k].used && address < g->res[k].hi && end > g->res[k].lo && g->drawn[k] > need)
            need = g->drawn[k];
    return need && g->started - need < g->pending ? need : 0;
}
int pt_vsa100_gpu_touch_busy(PtVsa100 *v, uint32_t address, unsigned bytes) {
    if (v->sli_lead && holds_rows_of(v->sli_lead->gpu, v) && pt_vsa100_gpu_touch_busy(v->sli_lead, address, bytes))
        return 1;
    uint64_t need = touch_need(v, address, bytes);
    return need && !v->gpu->backend.drawn_upto(v->gpu->backend.ctx, (unsigned)(v->gpu->started - need));
}
unsigned pt_vsa100_gpu_touch_keep(PtVsa100 *v, uint32_t address, unsigned bytes) {
    PtVsa100 *holder = v->sli_lead && holds_rows_of(v->sli_lead->gpu, v) ? v->sli_lead : v;
    uint64_t need = touch_need(holder, address, bytes);
    return need ? (unsigned)(holder->gpu->started - need) : UINT32_MAX;
}
void pt_vsa100_gpu_stipple(PtVsa100 *v) {
    if (v->gpu && ((v->gpu->tris && v->gpu->turns) || v->gpu->flight_turns))
        pt_vsa100_gpu_flush_for(v, PT_VSA_FLUSH_STIPPLE);
}
/* Whether g holds copies (or a batch) with rows of chip `other` (Buffer.other). */
static int holds_rows_of(const struct PtVsaGpu *g, const PtVsa100 *other) {
    for (unsigned k = 0; g && k < g->slots && g->resident; k++)
        if (g->res[k].used && g->res[k].other == other)
            return 1;
    for (unsigned i = 0; g && i < 4 && g->tris; i++)
        if (g->buffer[i].used && g->buffer[i].other == other)
            return 1;
    return 0;
}
/* The slave of an SLI pair run by the master (PtVsa100.exec_partner): the triangle and its state are the slave's
 * but for the rows it keeps, and the buffers lie alike in both memories - the master's batch draws them all, its
 * copies give each chip its rows (transfer_box), its counters count each chip's (counters). Two chips, the slave's
 * bands the master's other ones; no 3D write of the run taken by one chip alone (exec_skips). */
/* 1: SLI, each chip its bands; 2: SLI off on both, the same rows of both (twins: the driver's clears); 0 neither. */
static int sli_pair(const PtVsa100 *m, const PtVsa100 *f, const PtVsaState *s) {
    uint32_t a = s->sli, b = f->r3[SLI], mask = a & 255;
    int twins = !(a & (1u << 26)) && !(b & (1u << 26));
    if (m->exec_skips || f->exec_skips || !(f->r3[CHIPMASK] & (1u << (f->raster.chip_id & 31))) || !f->gpu ||
        memcmp(m->raster.secondary, f->raster.secondary, sizeof m->raster.secondary))
        return 0;
    if (!twins && (!(a & (1u << 26)) || !(b & (1u << 26)) || ((a ^ b) & ~0xff00u) || ((a >> 24) & 3) != 1 ||
                   !mask || ((((a >> 8) ^ (b >> 8)) & 255) != mask) || (((a >> 8) & ~a) & 255)))
        return 0;
    static const unsigned same[] = {COLOR_BASE, COLOR_STRIDE, AUX_BASE, AUX_STRIDE, AA};
    for (unsigned i = 0; i < sizeof same / sizeof same[0]; i++)
        if (m->r3[same[i]] != f->r3[same[i]])
            return 0;
    return twins ? 2 : 1;
}
/* A fill that writes every byte of the words it writes: what was there before does not count. */
static int fill_whole(const PtVsaState *s) {
    unsigned n = pt_vsa_bytes(s->render), smask = (s->stencil >> 16) & 255;
    uint32_t full = n == 4 ? 0xffffffffu : 0xffffu, cmask = (s->fbz & 512) ? pt_vsa_color_mask(s->render) : 0;
    uint32_t amask = (s->fbz & 1024 ? (n == 4 ? 0xffffffu : 0xffffu) : 0) | (n == 4 && smask == 255 ? 0xff000000u : 0);
    return (cmask || amask) && (!cmask || cmask == full) && (!amask || amask == full) && !(n == 4 && smask && smask != 255);
}
/* A twin fill (SLI off on both chips: the 3dfx driver's clears) in the SLI layout of the copy of the pair that holds its
 * buffer: lines L0..L1-1 of both memories are rows 2 L0..2 L1-1 of the pair where L0 and L1 are whole bands, and a fill
 * that does not depend on where it writes (no dither, origin at the top, no second clip rectangle) writes the same
 * bytes either way. As a twin its layout was not the triangles': the depth buffer's copy went back to the memory, the
 * batches waited for, at the clear and again at the first triangle - twice a frame. 1: s and *partner_sli as the SLI
 * fill of both chips. */
static int fill_as_sli(const PtVsa100 *v, const PtVsa100 *f, const PtVsaTri *t, PtVsaState *s, uint32_t *partner_sli) {
    const struct PtVsaGpu *g = v->gpu;
    if ((t->flags & (PT_VSA_TRI_DITHER | PT_VSA_TRI_SECONDARY)) || (s->fbz & (1u << 17)) || (s->clip_x1 >> 31))
        return 0;
    for (unsigned k = 0; g->resident && k < g->slots; k++) {
        const Buffer *r = &g->res[k];
        if (!r->used || r->other != f || !(r->sli & (1u << 26)) ||
            !((r->base == v->r3[COLOR_BASE] && r->stride == v->r3[COLOR_STRIDE]) ||
              (r->base == v->r3[AUX_BASE] && r->stride == v->r3[AUX_STRIDE])))
            continue;
        uint32_t sli = r->sli, band = (sli & 255), y0 = (s->clip_y >> 16) & 4095, y1 = s->clip_y & 4095;
        if (((sli >> 24) & 3) != 1 || !band || (band & (band - 1)) || ((sli >> 16) & 255) != band - 1 || y0 % band ||
            y1 % band || y1 <= y0 || 2 * y1 > 4095)
            return 0;
        s->sli = sli;
        s->clip_y = (2 * y0) << 16 | (2 * y1);
        *partner_sli = r->other_sli;
        return 1;
    }
    return 0;
}
static int gpu_triangle(PtVsa100 *v, const PtVsaTri *t, const PtVsaState *s);
int pt_vsa_gpu_triangle(PtVsa100 *v, const PtVsaTri *t, const PtVsaState *s) {
    /* the slave in a write its master ran first: its triangles in the order the master's were */
    if (v->exec_follow && v->sli_lead) {
        unsigned drawn = v->shared_at < v->shared_n && v->shared[v->shared_at];
        v->shared_at++;
        if (drawn)
            return 1; /* drawn in the master's batch, rows of both chips */
        if (holds_rows_of(v->sli_lead->gpu, v)) /* its own: its rows in the memory first */
            pt_vsa100_gpu_flush_for(v->sli_lead, PT_VSA_FLUSH_WALK);
    }
    PtVsa100 *f = v->exec_lead ? v->exec_partner : NULL;
    PtVsaState both;
    int shared = f && v->gpu ? sli_pair(v, f, s) : 0;
    if (shared == 2 && !((t->flags & PT_VSA_TRI_FILL) && fill_whole(s)))
        shared = 0; /* twins only where the old words do not count: the copy holds the master's */
    uint32_t partner_sli = f ? f->r3[SLI] : 0;
    if (shared) {
        both = *s;
        if (shared == 2 && fill_as_sli(v, f, t, &both, &partner_sli))
            shared = 1;
        if (holds_rows_of(f->gpu, f) || (f->gpu && f->gpu->tris)) /* the slave's own copies back first */
            pt_vsa100_gpu_flush_for(f, PT_VSA_FLUSH_CHANGE);
        v->sli_follow = f;
        f->sli_lead = v;
        v->gpu->partner_sli = partner_sli;
        both.sli |= PT_VSA_SLI_SHARED | (shared == 2 ? PT_VSA_SLI_TWIN : 0);
        s = &both;
    }
    int drawn = gpu_triangle(v, t, s);
    if (drawn && shared)
        v->gpu->stats.shared++;
    if (f && f->shared_n < sizeof f->shared)
        f->shared[f->shared_n++] = (uint8_t)(drawn && shared);
    return drawn;
}
static int gpu_triangle(PtVsa100 *v, const PtVsaTri *t, const PtVsaState *s) {
    struct PtVsaGpu *g = v->gpu;
    if (!g)
        return 0;
    unsigned why = pt_vsa_pipe_cpu(s), n = pt_vsa_bytes(s->render);
    /* the buffers of the triangle's pass: AA's second pass draws at the secondary bases with the same strides */
    unsigned pass = !!(t->flags & PT_VSA_TRI_SECONDARY);
    Buffer now[2], first[2];
    describe(&first[0], v, v->r3[COLOR_BASE], v->r3[COLOR_STRIDE], s->sli, n);
    describe(&first[1], v, v->r3[AUX_BASE], v->r3[AUX_STRIDE], s->sli, n);
    if (pass) {
        describe(&now[0], v, v->raster.secondary[0], v->r3[COLOR_STRIDE], s->sli, n);
        describe(&now[1], v, v->raster.secondary[1], v->r3[AUX_STRIDE], s->sli, n);
    } else
        now[0] = first[0], now[1] = first[1];
    PtVsaBox box = pt_vsa_tri_rows(t, s);
    /* A fill writes the stencil by its mask alone and reads no texels. One whose colour buffer is the aux buffer -
     * Glide clears the depth so, UT once a frame, and sets the colour buffer back before its triangles - is a fill
     * of the aux buffer: it leaves the batch's colour buffer to the records around it. */
    int fill = !!(t->flags & PT_VSA_TRI_FILL), aux = !!(t->flags & PT_VSA_TRI_AUX);
    int uses[2] = {!aux && pt_vsa_uses_color(s),
                   pt_vsa_uses_aux(s) || (fill && n == 4 && (s->stencil >> 16 & 255)) || (aux && (s->fbz & 512))};
    int textured = !fill && (s->path & (1u << 27));
    /* Its second pass is one as well where the secondary bases are one (Glide's 4x clears the depth so each frame on
     * both chips); the batch's second-pass colour buffer is left alone. Secondary bases apart, the pass writes two
     * buffers: the walk. */
    if (aux && pass && !why && v->raster.secondary[0] != v->raster.secondary[1])
        why = PT_VSA_CPU_AA;
    if (aux)
        now[0] = pass ? (g->seconds ? g->buffer[2] : now[1]) : g->tris && !g->open ? g->buffer[0] : now[1];
    int empty = box.x1 < box.x0 || box.y1 < box.y0; /* no pixel centre inside */
    /* every pixel of the box has to be a pixel of each buffer the state uses: the walk on the CPU stops the
     * command stream at the first one outside the memory, and a row wider than the buffer runs into the next */
    if (!why && (box.y0 < 0 || box.x1 >= 4096 || box.y1 >= 4096))
        why = PT_VSA_CPU_RANGE;
    for (unsigned i = 0; i < 2 && !why; i++)
        if (uses[i] && (box.x1 >= (int)now[i].width || box.y1 >= (int)now[i].rows))
            why = PT_VSA_CPU_RANGE;
    /* the bytes the triangle draws, and those its texels lie in: apart, or each pixel reads what the one before it
     * wrote, which only the walk does */
    Texels tex[2] = {{0, 0}, {0, 0}};
    for (unsigned i = 0; i < 2 && !why && !empty; i++)
        if (uses[i])
            include(&now[i], box, n);
    /* two buffers in the same bytes of the memory (a fill of the depth through a colour buffer laid out another
     * way): a batch has a copy of each */
    if (!why && now[0].used && now[1].used && now[0].lo < now[1].hi && now[1].lo < now[0].hi)
        why = PT_VSA_CPU_RANGE;
    /* the passes are drawn one after the other: the pixels of one pass may not lie in the other's buffers */
    for (unsigned i = 0; i < 2 && !why && g->tris; i++)
        for (unsigned k = 0; k < 2 && !why; k++)
            if (meets(&now[i], &g->buffer[2 * (1 - pass) + k]))
                why = PT_VSA_CPU_AA;
    if (!why && !empty && textured && !texels(t, s, tex))
        why = PT_VSA_CPU_TEXTURE;
    for (unsigned i = 0; i < 2 && !why; i++)
        if (now[i].used && (overlap(tex[0], now[i].lo, now[i].hi) || overlap(tex[1], now[i].lo, now[i].hi)))
            why = PT_VSA_CPU_TEXTURE;
    if (why) {
        g->stats.cpu[why]++;
        pt_vsa100_gpu_flush_for(v, PT_VSA_FLUSH_WALK);
        return 0;
    }
    if (empty)
        return 1;
    const PtVsaTmuTable *table[2] = {NULL, NULL};
    unsigned missing = 0;
    for (unsigned i = 0; textured && i <= pt_vsa_tex_first(s); i++)
        if (tabled(s->tmu[i].mode)) {
            table[i] = &v->texture.unit[i].table;
            missing += find(g, table[i]) < 0;
        }
    /* Texels are read from the card's memory as it is when the batch is drawn: ones the batch has drawn over wait
     * for the batch. (Pixels a later triangle draws over texels do not: the texels are read before.) */
    int apart = 1;
    for (unsigned i = 0; i < 4 && g->tris; i++) {
        const Buffer *b = &g->buffer[i];
        if (b->used && (overlap(tex[0], b->lo, b->hi) || overlap(tex[1], b->lo, b->hi)))
            apart = 0;
    }
    /* a stipple pattern is read from the register: the steps of the batch have to be in it */
    Buffer *own = &g->buffer[2 * pass];
    const Buffer *one = pass ? first : now; /* the first pass's buffers as the triangle's state has them */
    if (g->tris &&
        (g->bytes != n || (!g->open && !laid_alike(&g->buffer[0], &one[0])) || !laid_alike(&g->buffer[1], &one[1]) ||
         (g->turns && (s->fbz & 4)) ||
         (pass && g->seconds && (!laid_alike(&own[0], &now[0]) || !laid_alike(&own[1], &now[1]))) ||
         g->tables + missing > PT_VSA_BATCH_TABLES || !apart))
        draw_open(v, g, PT_VSA_FLUSH_CHANGE); /* the copies keep the buffers it drew */
    /* So do texels in pixels the copies hold for the card's memory - those copies back first - and a stipple
     * pattern while submitted batches step the register: the register whole first. */
    if (g->flight_turns && (s->fbz & 4))
        gpu_sync(v, g);
    for (unsigned i = 0; i < 2; i++)
        for (unsigned k = 0; k < g->slots && g->resident && tex[i].hi; k++)
            if (g->res[k].used && overlap(tex[i], g->res[k].lo, g->res[k].hi))
                give_back(v, g, tex[i].lo, tex[i].hi);
    PtVsaState fresh = *s;
    fresh.stipple = v->r3[STIPPLE];
    tables(g, table, &fresh);
    int known = g->states && !memcmp(&g->state[g->states - 1], &fresh, sizeof fresh);
    if (g->tris == PT_VSA_BATCH_TRIS || (g->states == PT_VSA_BATCH_STATES && !known)) {
        pt_vsa100_gpu_flush_for(v, PT_VSA_FLUSH_FULL);
        fresh.stipple = v->r3[STIPPLE];
        tables(g, table, &fresh);
        known = 0;
    }
    if (!g->tris) {
        g->bytes = n;
        g->open = 1;
        describe(&g->buffer[1], v, v->r3[AUX_BASE], v->r3[AUX_STRIDE], s->sli, n);
    }
    if (g->open && !aux) {
        g->open = 0;
        describe(&g->buffer[0], v, v->r3[COLOR_BASE], v->r3[COLOR_STRIDE], s->sli, n);
    }
    if (pass && !g->seconds) {
        g->buffer[2] = now[0];
        g->buffer[3] = now[1];
        g->buffer[2].used = g->buffer[3].used = 0;
    }
    if (!known) {
        g->texels[g->states][0] = tex[0];
        g->texels[g->states][1] = tex[1];
        g->state[g->states++] = fresh;
        for (unsigned i = 0; i < 2; i++)
            if (tex[i].hi) {
                g->all.lo = g->all.hi && g->all.lo < tex[i].lo ? g->all.lo : tex[i].lo;
                g->all.hi = g->all.hi > tex[i].hi ? g->all.hi : tex[i].hi;
            }
    }
    g->stats.textured += (unsigned)textured;
    g->tri[g->tris] = *t;
    g->tri[g->tris].state = g->states - 1;
    g->box = g->tris++ ? join(g->box, box) : box;
    g->seconds += pass;
    g->turns |= !(s->fbz & (1u << 12));
    /* The triangle is drawn later, at the flush; the registers took it now. A granule open over its pixels shows the
     * memory before it from here on - the trapping card's next access there flushes the batch (pt_vsa100_gpu_touch),
     * a read through an open granule does not fault - and the CPU's writes to its texels after it would reach the
     * batch: those granules close, the next access faults and touches. */
    for (unsigned i = 0; i < 2; i++) {
        if (!uses[i])
            continue;
        Buffer *b = &g->buffer[2 * pass + i], one = *b;
        include(b, box, n);
        one.used = 0;
        include(&one, box, n);
        pt_vsa100_view_close(v, one.lo, one.hi - one.lo);
    }
    for (unsigned i = 0; i < 2; i++)
        if (tex[i].hi)
            pt_vsa100_view_close(v, tex[i].lo, tex[i].hi - tex[i].lo);
    return 1;
}
int pt_vsa100_gpu_attach(PtVsa100 *v, const PtVsaGpuBackend *backend) {
    pt_vsa100_gpu_detach(v);
    v->gpu = calloc(1, sizeof *v->gpu);
    if (v->gpu && backend)
        v->gpu->backend = *backend;
    return v->gpu != NULL;
}
void pt_vsa100_gpu_detach(PtVsa100 *v) {
    if (!v->gpu)
        return;
    pt_vsa100_gpu_flush(v); /* and synced */
    for (unsigned k = 0; k < PT_VSA_SLOTS; k++)
        free(v->gpu->own[k]);
    free(v->gpu);
    v->gpu = NULL;
}
void pt_vsa100_gpu_stats(const PtVsa100 *v, PtVsaGpuStats *out) {
    *out = v->gpu ? v->gpu->stats : (PtVsaGpuStats){0};
}
