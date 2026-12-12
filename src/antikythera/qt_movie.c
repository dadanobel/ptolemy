/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Finite clips only. Inspect the complete timeline before publishing any bytes. */
#include "qt_movie.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum {
    INPUT_MAX = 64 << 20,
    OUTPUT_MAX = 96 << 20,
    SAMPLE_MAX = 240000
};
typedef struct {
    const uint8_t *p;
    size_t n;
} Span;
typedef struct {
    const uint8_t *type;
    Span data;
} Box;
typedef struct {
    uint32_t offset, size, duration, sync, chunk;
} Sample;
typedef struct {
    uint32_t id, scale, width, height, channels, rate;
    uint32_t def_duration, def_size, def_flags, count, capacity, duration;
    uint64_t start;
    Span config;
    Sample *samples;
    uint32_t frame_ticks90k;
    int trex;
} Track;
typedef struct {
    Track tracks[2];
    unsigned count;
    size_t inspected;
    Span source;
} Movie;

static unsigned be16(const uint8_t *p) {
    return p[0] * 256u + p[1];
}
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)be16(p) << 16 | be16(p + 2);
}
static uint64_t be64(const uint8_t *p) {
    return (uint64_t)be32(p) << 32 | be32(p + 4);
}
/* The next n bytes of s as v; 0 when s is shorter. */
static int take(Span *s, size_t n, Span *v) {
    if (n > s->n)
        return 0;
    *v = (Span){s->p, n};
    s->p += n;
    s->n -= n;
    return 1;
}
/* The next big-endian 32-bit word of s. */
static int word(Span *s, uint32_t *v) {
    Span z;
    if (!take(s, 4, &z))
        return 0;
    *v = be32(z.p);
    return 1;
}
/* The next box of s (size, type, payload; 64-bit sizes too); 0 at the end or for a box that does not fit. */
static int next(Span *s, Box *b) {
    if (s->n < 8)
        return 0;
    size_t header = 8;
    uint64_t n = be32(s->p);
    if (n == 1) {
        if (s->n < 16)
            return 0;
        header = 16;
        n = be64(s->p + 8);
    }
    if (!n)
        n = s->n;
    if (n < header || n > s->n)
        return 0;
    b->type = s->p + 4;
    b->data = (Span){s->p + header, (size_t)n - header};
    s->p += n;
    s->n -= n;
    return 1;
}
static int is(Box b, const char *name) {
    return memcmp(b.type, name, 4) == 0;
}
/* The only box `name` in s; 0 when there is none or more than one. */
static int unique(Span s, const char *name, Span *out) {
    int count = 0;
    Box b;
    while (s.n) {
        if (!next(&s, &b))
            return 0;
        if (is(b, name)) {
            *out = b.data;
            count++;
        }
    }
    return count == 1;
}
typedef struct {
    const uint8_t *p;
    size_t n, bit;
} Bits;
/* The next n bits of an H.264 bit string. */
static int bits(Bits *b, unsigned n, uint32_t *v) {
    if (b->bit + n > b->n * 8)
        return 0;
    *v = 0;
    while (n--) {
        *v = (*v << 1) | ((b->p[b->bit / 8] >> (7 - b->bit % 8)) & 1);
        b->bit++;
    }
    return 1;
}
/* An unsigned Exp-Golomb value. */
static int ue(Bits *b, uint32_t *v) {
    uint32_t x;
    unsigned leading = 0;
    while (bits(b, 1, &x)) {
        if (x) {
            if (!bits(b, leading, &x))
                return 0;
            *v = ((1u << leading) - 1) + x;
            return 1;
        }
        if (++leading > 24)
            return 0;
    }
    return 0;
}
/* Deliberately narrower than AVC: one progressive Baseline SPS/PPS; validate
 * the decoder envelope against the SPS, not just the avcC summary. */
static int avc_config(Track *t, Span c) {
    if (c.n < 12 || c.p[0] != 1 || c.p[1] != 66 || c.p[3] > 31 || c.p[4] != 255 || c.p[5] != 225)
        return 0;
    size_t sn = be16(c.p + 6);
    if (sn < 5 || sn > 512 || sn + 11 > c.n)
        return 0;
    const uint8_t *s = c.p + 8, *pp = s + sn;
    if (s[0] != 0x67 || memcmp(s + 1, c.p + 1, 3) || pp[0] != 1 || sn + 11u + be16(pp + 1) != c.n || !be16(pp + 1) ||
        (pp[3] & 31) != 8)
        return 0;
    uint8_t data[512];
    size_t n = 0;
    for (size_t i = 4; i < sn; i++) {
        if (i >= 6 && s[i] == 3 && !s[i - 1] && !s[i - 2]) {
            if (i + 1 >= sn || s[i + 1] > 3)
                return 0;
            continue;
        }
        data[n++] = s[i];
    }
    Bits b = {data, n, 0};
    uint32_t id, log2, poc, refs, gaps, w, h, progressive, x;
    if (!ue(&b, &id) || id > 31 || !ue(&b, &log2) || log2 > 12 || !ue(&b, &poc) || (poc != 0 && poc != 2) ||
        (poc == 0 && (!ue(&b, &x) || x > 12)) || !ue(&b, &refs) || refs > 4 || !bits(&b, 1, &gaps) || gaps ||
        !ue(&b, &w) || !ue(&b, &h) || w >= 80 || h >= 45 || !bits(&b, 1, &progressive) || !progressive ||
        !bits(&b, 1, &x) || !bits(&b, 1, &x))
        return 0;
    uint32_t crop[4] = {0};
    if (x)
        for (unsigned i = 0; i < 4; i++)
            if (!ue(&b, &crop[i]) || crop[i] > 640)
                return 0;
    uint32_t cw = (w + 1) * 16, ch = (h + 1) * 16, dx = 2 * (crop[0] + crop[1]), dy = 2 * (crop[2] + crop[3]);
    if (dx >= cw || dy >= ch || (t->width && (cw - dx != t->width || ch - dy != t->height)))
        return 0;
    t->width = cw - dx;
    t->height = ch - dy;
    /* HLS transport streams need a final frame duration; use declared fixed VUI timing. */
    uint32_t vui = 0, present = 0;
    if (!bits(&b, 1, &vui))
        return 0;
    if (vui) {
        if (!bits(&b, 1, &present))
            return 0;
        if (present && (!bits(&b, 8, &x) || (x == 255 && !bits(&b, 32, &x))))
            return 0;
        if (!bits(&b, 1, &present) || (present && !bits(&b, 1, &x)))
            return 0;
        if (!bits(&b, 1, &present))
            return 0;
        if (present && (!bits(&b, 4, &x) || !bits(&b, 1, &x) || (x && !bits(&b, 24, &x))))
            return 0;
        if (!bits(&b, 1, &present) || (present && (!ue(&b, &x) || !ue(&b, &x))))
            return 0;
        if (!bits(&b, 1, &present))
            return 0;
        if (present) {
            uint32_t units, scale, fixed;
            if (!bits(&b, 32, &units) || !bits(&b, 32, &scale) || !bits(&b, 1, &fixed) || !units || !scale)
                return 0;
            uint64_t ticks = (uint64_t)units * 180000;
            if (fixed && !(ticks % scale) && ticks / scale <= UINT32_MAX)
                t->frame_ticks90k = (uint32_t)(ticks / scale);
        }
    }
    t->config = c;
    return 1;
}
/* An MPEG-4 descriptor with this tag (esds), its length in 7-bit groups. */
static int descriptor(Span *s, unsigned tag, Span *out) {
    if (s->n < 2 || *s->p++ != tag)
        return 0;
    s->n--;
    size_t n = 0;
    for (unsigned i = 0; i < 4 && s->n; i++) {
        unsigned v = *s->p++;
        s->n--;
        n = (n << 7) | (v & 127);
        if (!(v & 128))
            return take(s, n, out);
    }
    return 0;
}
/* The track's esds: AAC-LC (object type 2) at 48 kHz or less, mono or stereo; rate and channels into the track. */
static int aac_config(Track *t, Span c) {
    Span tmp, es, dec, asc;
    if (c.n < 4 || be32(c.p) || !take(&c, 4, &tmp) || !descriptor(&c, 3, &es) || !take(&es, 3, &tmp) || tmp.p[2] ||
        !descriptor(&es, 4, &dec) || !take(&dec, 13, &tmp) || tmp.p[0] != 0x40 || (tmp.p[1] >> 2) != 5 ||
        !descriptor(&dec, 5, &asc) || asc.n != 2)
        return 0;
    uint32_t v = be16(asc.p), index = (v >> 7) & 15;
    const unsigned rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    if ((v >> 11) != 2 || index >= 13 || rates[index] > 48000 || ((v >> 3) & 15) < 1 || ((v >> 3) & 15) > 2 || (v & 7))
        return 0;
    t->rate = rates[index];
    t->channels = (v >> 3) & 15;
    t->config = asc;
    return 1;
}
/* One track of the init segment (H.264 video or AAC audio): its IDs, time scale, size and decoder configuration. NULL,
 * or the reason it is refused. */
static const char *init_track(Track *t, Span trak) {
    Span tkhd, mdia, mdhd, hdlr, minf, stbl, stsd, entries, dinf, dref, tmp;
    Box e, url;
    if (!unique(trak, "tkhd", &tkhd) || tkhd.n < 24 || tkhd.p[0] > 1 || !unique(trak, "mdia", &mdia) ||
        !unique(mdia, "hdlr", &hdlr) || hdlr.n < 12 || !unique(mdia, "mdhd", &mdhd) || mdhd.n < 24 || mdhd.p[0] > 1 ||
        !unique(mdia, "minf", &minf) || !unique(minf, "dinf", &dinf) || !unique(dinf, "dref", &dref) ||
        !take(&dref, 8, &tmp) || be32(tmp.p + 4) != 1 || !next(&dref, &url) || dref.n || !is(url, "url ") ||
        url.data.n != 4 || be32(url.data.p) != 1 || !unique(minf, "stbl", &stbl) || !unique(stbl, "stsd", &stsd) ||
        !take(&stsd, 8, &tmp) || be32(tmp.p + 4) != 1 || !next(&stsd, &e) || stsd.n || e.data.n < 8 ||
        be16(e.data.p + 6) != 1)
        return "invalid track or external data reference";
    if (tkhd.n != (tkhd.p[0] ? 96u : 84u) || mdhd.n != (mdhd.p[0] ? 36u : 24u))
        return "invalid track headers";
    const char *tables[] = {"stts", "stsc", "stsz"};
    for (unsigned i = 0; i < 3; i++) {
        if (!unique(stbl, tables[i], &tmp) || tmp.n != (i == 2 ? 12u : 8u) || be32(tmp.p) || be32(tmp.p + 4) ||
            (i == 2 && be32(tmp.p + 8)))
            return "init segment contains unindexed samples";
    }
    Span co32, co64;
    int a = unique(stbl, "stco", &co32), b = unique(stbl, "co64", &co64);
    if (a == b)
        return "invalid init chunk table";
    tmp = a ? co32 : co64;
    if (tmp.n != 8 || be64(tmp.p))
        return "init segment contains chunks";
    Box child;
    while (trak.n) {
        if (!next(&trak, &child))
            return "invalid track box";
        if (is(child, "edts"))
            return "edit list not supported";
    }
    t->id = be32(tkhd.p + (tkhd.p[0] ? 20 : 12));
    t->scale = be32(mdhd.p + (mdhd.p[0] ? 20 : 12));
    if (!t->id || !t->scale)
        return "invalid track identity or timescale";
    entries = e.data;
    if (is(e, "avc1") && !memcmp(hdlr.p + 8, "vide", 4) && take(&entries, 78, &tmp)) {
        t->width = be16(tmp.p + 24);
        t->height = be16(tmp.p + 26);
        if (!unique(entries, "avcC", &tmp) || !avc_config(t, tmp))
            return "AVC requires progressive Baseline, level <= 3.1, <= 4 references, matching dimensions";
    } else if (is(e, "mp4a") && !memcmp(hdlr.p + 8, "soun", 4) && take(&entries, 28, &tmp) && !be16(tmp.p + 8)) {
        if (!unique(entries, "esds", &tmp) || !aac_config(t, tmp))
            return "audio requires AAC-LC, mono or stereo, <= 48000 Hz";
    } else
        return "unsupported track or encrypted sample description";
    return NULL;
}
/* The moov of the init segment: one video and at most one audio track, and the fragment defaults (trex). */
static const char *init_movie(Movie *m, Span moov) {
    Box b;
    Span ext;
    Span mvhd;
    if (!unique(moov, "mvhd", &mvhd) || mvhd.n < 100 || mvhd.p[0] > 1 || mvhd.n != (mvhd.p[0] ? 112u : 100u) ||
        !be32(mvhd.p + (mvhd.p[0] ? 20 : 12)))
        return "invalid movie header";
    if (!unique(moov, "mvex", &ext))
        return "complete fragmented init segment required";
    while (moov.n) {
        if (!next(&moov, &b))
            return "invalid moov";
        if (!is(b, "trak"))
            continue;
        if (m->count == 2)
            return "at most one audio and one video track";
        Track *t = &m->tracks[m->count];
        const char *e = init_track(t, b.data);
        if (e)
            return e;
        if (m->count && (m->tracks[0].id == t->id || !!m->tracks[0].width == !!t->width))
            return "duplicate track";
        m->count++;
    }
    while (ext.n) {
        if (!next(&ext, &b))
            return "invalid mvex";
        if (!is(b, "trex"))
            continue;
        if (b.data.n != 24 || be32(b.data.p) || be32(b.data.p + 8) != 1)
            return "invalid trex";
        Track *t = NULL;
        for (unsigned i = 0; i < m->count; i++)
            if (m->tracks[i].id == be32(b.data.p + 4))
                t = &m->tracks[i];
        if (!t || t->trex)
            return "unknown or duplicate defaults";
        t->trex = 1;
        t->def_duration = be32(b.data.p + 12);
        t->def_size = be32(b.data.p + 16);
        t->def_flags = be32(b.data.p + 20);
    }
    for (unsigned i = 0; i < m->count; i++)
        if (!m->tracks[i].trex)
            return "missing defaults";
    return m->count ? NULL : "missing tracks";
}
/* Whether an H.264 sample (length-prefixed NAL units) is well formed with one kind of slice, IDR (*sync) or not. */
static int avc_sample(Span s, int *sync) {
    int vcl = 0;
    *sync = 0;
    while (s.n) {
        uint32_t n;
        Span unit;
        if (!word(&s, &n) || !n || !take(&s, n, &unit) || (unit.p[0] & 128))
            return 0;
        unsigned type = unit.p[0] & 31;
        if (type == 1 || type == 5) {
            if (vcl && *sync != (type == 5))
                return 0;
            vcl = 1;
            *sync = (type == 5);
        } else if (type != 6 && type != 9 && type != 12)
            return 0;
    }
    return vcl;
}
/* A sample more for the track, within the limits of the output. */
static int add_sample(Track *t, Sample s) {
    if (t->count >= SAMPLE_MAX || s.duration > UINT32_MAX - t->duration || !s.duration || !s.size)
        return 0;
    if (t->count == t->capacity) {
        unsigned n = t->capacity ? 2 * t->capacity : 128;
        Sample *a = realloc(t->samples, n * sizeof(*a));
        if (!a)
            return 0;
        t->samples = a;
        t->capacity = n;
    }
    t->samples[t->count++] = s;
    t->duration += s.duration;
    return 1;
}
/* One traf of a moof: its samples (trun, with the tfhd defaults) into the track, their offsets in the input. */
static const char *fragment(Movie *m, Span traf, size_t moof, size_t first, size_t end) {
    Span hdr, time;
    uint32_t flags, id;
    if (!unique(traf, "tfhd", &hdr) || !word(&hdr, &flags) || !(flags & 0x20000) || (flags & ~0x2003au) ||
        !word(&hdr, &id) || !unique(traf, "tfdt", &time) || (time.n != 8 && time.n != 12) ||
        be32(time.p) != (time.n == 8 ? 0u : 0x1000000u))
        return "fragment needs relative offsets and decode time";
    Track *t = NULL;
    for (unsigned i = 0; i < m->count; i++)
        if (m->tracks[i].id == id)
            t = &m->tracks[i];
    if (!t)
        return "unknown fragment track";
    uint32_t desc = 1, dur = t->def_duration, size = t->def_size, dep = t->def_flags;
    if (((flags & 2) && (!word(&hdr, &desc) || desc != 1)) || ((flags & 8) && !word(&hdr, &dur)) ||
        ((flags & 16) && !word(&hdr, &size)) || ((flags & 32) && !word(&hdr, &dep)) || hdr.n)
        return "invalid track fragment defaults";
    uint64_t base = time.n == 8 ? be32(time.p + 4) : be64(time.p + 4);
    if (!t->count)
        t->start = base;
    if (base < t->start || base - t->start != t->duration)
        return "discontinuous decode timeline";
    size_t at = 0;
    int runs = 0;
    while (traf.n) {
        Box b;
        if (!next(&traf, &b))
            return "invalid traf";
        if (is(b, "tfhd") || is(b, "tfdt"))
            continue;
        if (!is(b, "trun"))
            return "unsupported track fragment metadata";
        uint32_t f, count, offset, first_dep = dep;
        Span run = b.data;
        if (!word(&run, &f) || (f & ~0x01000f05u) || ((f & 4) && (f & 0x400)) || !word(&run, &count) || !count ||
            count > SAMPLE_MAX - t->count)
            return "invalid fragment run";
        if (f & 1) {
            if (!word(&run, &offset) || offset > INT32_MAX || (uint64_t)moof + offset > end)
                return "invalid data offset";
            at = moof + offset;
        } else if (!runs)
            return "first run needs a data offset";
        if ((f & 4) && !word(&run, &first_dep))
            return "missing first sample flags";
        for (uint32_t i = 0; i < count; i++) {
            uint32_t d = dur, z = size, sd = i ? dep : first_dep, ct = 0;
            if (((f & 0x100) && !word(&run, &d)) || ((f & 0x200) && !word(&run, &z)) ||
                ((f & 0x400) && !word(&run, &sd)) || ((f & 0x800) && !word(&run, &ct)) || at < first || at > end ||
                z > end - at)
                return "sample outside media data";
            if (ct)
                return "composition reordering not supported";
            if (z > m->source.n - m->inspected)
                return "repeated media data";
            m->inspected += z;
            int sync = 1;
            if (t->width && !avc_sample((Span){m->source.p + at, z}, &sync))
                return "invalid AVC sample or parameter change";
            if (t->width && ((sd & 0x10000) != 0) == sync)
                return "AVC sync flag differs from sample";
            if (!t->count && !sync)
                return "segment must start at a keyframe";
            if (!add_sample(t, (Sample){(uint32_t)at, z, d, (unsigned)sync, 0}))
                return "invalid sample duration, size or count";
            at += z;
        }
        if (run.n)
            return "excess run bytes";
        runs++;
    }
    return runs ? NULL : "empty track fragment";
}
typedef struct {
    uint8_t *p;
    size_t n, cap;
    int failed;
} Writer;
/* n bytes into the output; past OUTPUT_MAX the writer fails. */
static void put(Writer *w, const void *p, size_t n) {
    if (w->failed || n > OUTPUT_MAX - w->n) {
        w->failed = 1;
        return;
    }
    size_t need = w->n + n;
    if (need > w->cap) {
        size_t cap = w->cap ? w->cap : 512;
        while (cap < need)
            cap = cap > OUTPUT_MAX / 2 ? OUTPUT_MAX : cap * 2;
        uint8_t *buf = realloc(w->p, cap);
        if (!buf) {
            w->failed = 1;
            return;
        }
        w->p = buf;
        w->cap = cap;
    }
    if (n)
        memcpy(w->p + w->n, p, n);
    w->n += n;
}
/* n zero bytes into the output. */
static void zeros(Writer *w, size_t n) {
    static const uint8_t pad[80] = {0};
    while (n) {
        size_t k = n > sizeof pad ? sizeof pad : n;
        put(w, pad, k);
        n -= k;
    }
}
static void u16(Writer *w, unsigned v) {
    uint8_t b[] = {v >> 8, v};
    put(w, b, 2);
}
static void u32(Writer *w, uint32_t v) {
    u16(w, v >> 16);
    u16(w, v);
}
/* A box header with its size to patch (patch32) when the box ends; returns where it starts. */
static size_t begin(Writer *w, const char *type) {
    size_t at = w->n;
    u32(w, 0);
    put(w, type, 4);
    return at;
}
/* A big-endian word written over the output at `at`. */
static void patch32(Writer *w, size_t at, uint32_t v) {
    if (w->failed || w->n < 4 || at > w->n - 4) {
        w->failed = 1;
        return;
    }
    w->p[at] = v >> 24;
    w->p[at + 1] = v >> 16;
    w->p[at + 2] = v >> 8;
    w->p[at + 3] = v;
}
static void finish(Writer *w, size_t at) {
    patch32(w, at, (uint32_t)(w->n - at));
}
/* The identity transformation matrix of mvhd and tkhd. */
static void matrix(Writer *w) {
    u32(w, 1u << 16);
    zeros(w, 12);
    u32(w, 1u << 16);
    zeros(w, 12);
    u32(w, 1u << 30);
}
/* A track's stbl for a progressive movie: stsd, stts, stss, stsc, stsz and stco. */
static void sample_table(Writer *w, Track *t) {
    size_t stbl = begin(w, "stbl"), stsd = begin(w, "stsd");
    u32(w, 0);
    u32(w, 1);
    size_t entry = begin(w, t->width ? "avc1" : "mp4a");
    zeros(w, 6);
    u16(w, 1);
    if (t->width) {
        zeros(w, 16);
        u16(w, t->width);
        u16(w, t->height);
        u32(w, 72u << 16);
        u32(w, 72u << 16);
        u32(w, 0);
        u16(w, 1);
        zeros(w, 32);
        u16(w, 24);
        u16(w, 65535);
        size_t avcc = begin(w, "avcC");
        put(w, t->config.p, t->config.n);
        finish(w, avcc);
    } else {
        zeros(w, 8);
        u16(w, t->channels);
        u16(w, 16);
        u32(w, 0);
        u32(w, t->rate << 16);
        size_t esds = begin(w, "esds");
        u32(w, 0);
        const uint8_t es[] = {3, 25, 0, 1, 0, 4, 17, 0x40, 0x15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 2};
        put(w, es, sizeof es);
        put(w, t->config.p, 2);
        put(w, "\x06\x01\x02", 3);
        finish(w, esds);
    }
    finish(w, entry);
    finish(w, stsd);
    size_t stts = begin(w, "stts");
    u32(w, 0);
    size_t cnt = w->n;
    u32(w, 0);
    unsigned runs = 0;
    for (unsigned i = 0; i < t->count;) {
        unsigned j = i + 1;
        while (j < t->count && t->samples[j].duration == t->samples[i].duration)
            j++;
        u32(w, j - i);
        u32(w, t->samples[i].duration);
        runs++;
        i = j;
    }
    patch32(w, cnt, runs);
    finish(w, stts);
    size_t stsc = begin(w, "stsc");
    u32(w, 0);
    u32(w, 1);
    u32(w, 1);
    u32(w, 1);
    u32(w, 1);
    finish(w, stsc);
    size_t stsz = begin(w, "stsz");
    u32(w, 0);
    u32(w, 0);
    u32(w, t->count);
    for (unsigned i = 0; i < t->count; i++)
        u32(w, t->samples[i].size);
    finish(w, stsz);
    if (t->width) {
        size_t stss = begin(w, "stss");
        u32(w, 0);
        cnt = w->n;
        u32(w, 0);
        unsigned sync = 0;
        for (unsigned i = 0; i < t->count; i++)
            if (t->samples[i].sync) {
                u32(w, i + 1);
                sync++;
            }
        patch32(w, cnt, sync);
        finish(w, stss);
    }
    size_t stco = begin(w, "stco");
    u32(w, 0);
    u32(w, t->count);
    for (unsigned i = 0; i < t->count; i++) {
        t->samples[i].chunk = (uint32_t)w->n;
        u32(w, 0);
    }
    finish(w, stco);
    finish(w, stbl);
}
static uint64_t milliseconds(const Track *t) {
    return ((uint64_t)t->duration * 1000 + t->scale - 1) / t->scale;
}
/* A trak: tkhd, mdia (mdhd, hdlr, minf with the media header and dinf) and the sample table. */
static void track_header(Writer *w, Track *t, unsigned id) {
    size_t trak = begin(w, "trak"), tkhd = begin(w, "tkhd");
    u32(w, 7);
    zeros(w, 8);
    u32(w, id);
    u32(w, 0);
    u32(w, (uint32_t)milliseconds(t));
    zeros(w, 12);
    u16(w, t->width ? 0 : 256);
    u16(w, 0);
    matrix(w);
    u32(w, t->width << 16);
    u32(w, t->height << 16);
    finish(w, tkhd);
    size_t mdia = begin(w, "mdia"), mdhd = begin(w, "mdhd");
    zeros(w, 12);
    u32(w, t->scale);
    u32(w, t->duration);
    u16(w, 0x55c4);
    u16(w, 0);
    finish(w, mdhd);
    size_t hdlr = begin(w, "hdlr");
    zeros(w, 8);
    put(w, t->width ? "vide" : "soun", 4);
    zeros(w, 13);
    finish(w, hdlr);
    size_t minf = begin(w, "minf"), media = begin(w, t->width ? "vmhd" : "smhd");
    u32(w, t->width ? 1 : 0);
    zeros(w, t->width ? 8 : 4);
    finish(w, media);
    size_t dinf = begin(w, "dinf"), dref = begin(w, "dref");
    u32(w, 0);
    u32(w, 1);
    size_t url = begin(w, "url ");
    u32(w, 1);
    finish(w, url);
    finish(w, dref);
    finish(w, dinf);
    sample_table(w, t);
    finish(w, minf);
    finish(w, mdia);
    finish(w, trak);
}
/* The progressive movie: ftyp, moov with every sample's offset, then mdat with the samples in order. */
static const char *serialize(Movie *m, uint8_t **dst, size_t *length) {
    uint32_t duration = 0;
    for (unsigned i = 0; i < m->count; i++) {
        Track *t = &m->tracks[i], *first = &m->tracks[0];
        if (!t->count || milliseconds(t) > UINT32_MAX)
            return "missing samples or movie too long";
        if (t->start / t->scale != first->start / first->scale ||
            (t->start % t->scale) * first->scale != (first->start % first->scale) * t->scale)
            return "unmatched track start times";
        if (milliseconds(t) > duration)
            duration = (uint32_t)milliseconds(t);
    }
    Writer w = {0};
    size_t ftyp = begin(&w, "ftyp");
    put(&w, "isom", 4);
    u32(&w, 0x200);
    put(&w, "isommp41avc1", 12);
    finish(&w, ftyp);
    size_t moov = begin(&w, "moov"), mvhd = begin(&w, "mvhd");
    zeros(&w, 12);
    u32(&w, 1000);
    u32(&w, duration);
    u32(&w, 65536);
    u16(&w, 256);
    zeros(&w, 10);
    matrix(&w);
    zeros(&w, 24);
    u32(&w, m->count + 1);
    finish(&w, mvhd);
    for (unsigned i = 0; i < m->count; i++)
        track_header(&w, &m->tracks[i], i + 1);
    finish(&w, moov);
    size_t mdat = begin(&w, "mdat");
    uint32_t idx[2] = {0}, dts[2] = {0};
    while (!w.failed) {
        unsigned pick = 2;
        for (unsigned k = 0; k < m->count; k++) {
            if (idx[k] == m->tracks[k].count)
                continue;
            if (pick == 2 || (uint64_t)dts[k] * m->tracks[pick].scale < (uint64_t)dts[pick] * m->tracks[k].scale)
                pick = k;
        }
        if (pick == 2)
            break;
        Sample s = m->tracks[pick].samples[idx[pick]++];
        patch32(&w, s.chunk, (uint32_t)w.n);
        put(&w, m->source.p + s.offset, s.size);
        dts[pick] += s.duration;
    }
    finish(&w, mdat);
    if (w.failed) {
        free(w.p);
        return "output limit or allocation failed";
    }
    *dst = w.p;
    *length = w.n;
    return NULL;
}
/* HLS transport-stream profile: one program, complete PSI sections, one access
 * unit per video PES, ADTS frames contained in an audio PES. No network access. */
typedef struct {
    unsigned pid, cc;
    int have_cc, started, video;
    uint64_t first_pts;
    Writer pes;
    Track *track;
} TSStream;
typedef struct {
    Movie m;
    Writer media;
    unsigned program, pmt_pid, streams;
    TSStream stream[2];
    uint8_t avcc[1024], sps[512], pps[256], asc[2];
    size_t sn, pn;
} Transport;

/* Whether a PSI section's CRC-32 (MPEG-2) is right. */
static int psi_crc_ok(Span s) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < s.n; i++) {
        crc ^= (uint32_t)s.p[i] << 24;
        for (unsigned j = 0; j < 8; j++)
            crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7u : 0);
    }
    return crc == 0;
}
/* A PAT or PMT section on pid: the one program's PMT PID, then its H.264 and AAC elementary streams. */
static const char *program_table(Transport *ts, unsigned pid, Span s, int start) {
    Span junk, section;
    if (!start || !s.n)
        return "split PSI sections not supported";
    unsigned pointer = s.p[0];
    if (!take(&s, pointer + 1, &junk) || s.n < 3)
        return "invalid PSI pointer";
    unsigned len = ((s.p[1] & 15) << 8) | s.p[2];
    if (len > 1021 || len < 9 || !take(&s, len + 3, &section) || !psi_crc_ok(section))
        return "invalid PSI length or CRC";
    for (size_t i = 0; i < s.n; i++)
        if (s.p[i] != 0xff)
            return "multiple PSI sections in packet";
    const uint8_t *h = section.p;
    if (!(h[1] & 0x80) || !(h[5] & 1) || h[6] || h[7])
        return "unsupported PSI section";
    if (!pid) {
        if (h[0] || len != 13 || !be16(h + 8))
            return "single program PAT required";
        unsigned number = be16(h + 8), pmt = be16(h + 10) & 8191;
        if (pmt < 16 || pmt == 8191 || (ts->program && (ts->program != number || ts->pmt_pid != pmt)))
            return "changed transport program";
        ts->program = number;
        ts->pmt_pid = pmt;
        return NULL;
    }
    if (h[0] != 2 || be16(h + 3) != ts->program || len < 13)
        return "invalid PMT";
    Span entries = {h + 12, section.n - 16};
    if (!take(&entries, be16(h + 10) & 4095, &junk))
        return "invalid program descriptor length";
    unsigned count = 0;
    while (entries.n) {
        if (!take(&entries, 5, &junk))
            return "invalid PMT stream";
        unsigned type = junk.p[0], id = be16(junk.p + 1) & 8191, n = be16(junk.p + 3) & 4095;
        if (!take(&entries, n, &junk))
            return "invalid stream descriptor length";
        if (type == 0x15 && id != pid)
            continue; /* timed ID3 is outside the output */
        if ((type != 0x1b && type != 0x0f) || count == 2 || id < 16 || id == 8191 || id == pid)
            return "unsupported TS program streams";
        if (count && (ts->stream[0].pid == id || ts->stream[0].video == (type == 0x1b)))
            return "duplicate program stream";
        TSStream *st = &ts->stream[count];
        if (ts->streams && (count >= ts->streams || st->pid != id || st->video != (type == 0x1b)))
            return "PMT layout changed";
        st->pid = id;
        st->video = type == 0x1b;
        st->track = &ts->m.tracks[count];
        count++;
    }
    if (!count || (ts->streams && ts->streams != count))
        return "empty or changed PMT";
    ts->streams = ts->m.count = count;
    return NULL;
}
/* A PES header's 33-bit PTS or DTS, its marker bits checked. */
static int timestamp(const uint8_t *p, unsigned prefix, uint64_t *pts) {
    if ((p[0] >> 4) != prefix || !(p[0] & 1) || !(p[2] & 1) || !(p[4] & 1))
        return 0;
    *pts = (uint64_t)((p[0] >> 1) & 7) << 30 | (uint64_t)(be16(p + 1) >> 1) << 15 | (be16(p + 3) >> 1);
    return 1;
}
/* The next Annex B start code from i (00 00 01, or 00 00 00 01: *n its length). */
static size_t start_code(Span s, size_t i, unsigned *n) {
    for (; i + 2 < s.n; i++) {
        if (s.p[i] || s.p[i + 1])
            continue;
        if (s.p[i + 2] == 1) {
            *n = 3;
            return i;
        }
        if (i + 3 < s.n && !s.p[i + 2] && s.p[i + 3] == 1) {
            *n = 4;
            return i;
        }
    }
    return s.n;
}
/* One video PES: its Annex B access unit as a length-prefixed sample; SPS and PPS make the decoder configuration. */
static const char *video_pes(Transport *ts, Track *t, Span s) {
    size_t off = ts->media.n, from = 0;
    unsigned n = 0;
    from = start_code(s, 0, &n);
    if (from == s.n)
        return "Annex B start code required";
    for (size_t i = 0; i < from; i++)
        if (s.p[i])
            return "invalid leading Annex B byte";
    unsigned vcl = 0;
    int sync = 0;
    while (from < s.n) {
        size_t first = from + n;
        size_t pos = start_code(s, first, &n), end = pos;
        while (end > first && !s.p[end - 1])
            end--;
        Span unit = {s.p + first, end - first};
        if (!unit.n || unit.p[0] & 128)
            return "invalid Annex B unit";
        unsigned type = unit.p[0] & 31;
        if (type == 7 || type == 8) {
            size_t cap = type == 7 ? sizeof ts->sps : sizeof ts->pps, *len = type == 7 ? &ts->sn : &ts->pn;
            uint8_t *dst = type == 7 ? ts->sps : ts->pps;
            if (unit.n > cap || (*len && (*len != unit.n || memcmp(dst, unit.p, unit.n))))
                return "video parameter set changed";
            *len = unit.n;
            memcpy(dst, unit.p, unit.n);
        } else {
            if (type == 1 || type == 5) {
                /* This profile has exactly one slice per PES. Splitting by start
                 * codes alone cannot identify arbitrary multi-slice pictures. */
                if (vcl++ || unit.n < 2 || !(unit.p[1] & 128))
                    return "one complete single-slice picture per PES required";
                sync = (type == 5);
            } else if (type != 6 && type != 9 && type != 12)
                return "unsupported AVC NAL unit";
            u32(&ts->media, (uint32_t)unit.n);
            put(&ts->media, unit.p, unit.n);
        }
        from = pos;
    }
    if (!t->config.n) {
        if (ts->sn < 5 || !ts->pn || !sync)
            return "TS needs initial SPS, PPS and IDR";
        uint8_t *v = ts->avcc;
        v[0] = 1;
        memcpy(v + 1, ts->sps + 1, 3);
        v[4] = 255;
        v[5] = 225;
        v[6] = ts->sn >> 8;
        v[7] = ts->sn;
        memcpy(v + 8, ts->sps, ts->sn);
        size_t j = 8 + ts->sn;
        v[j++] = 1;
        v[j++] = ts->pn >> 8;
        v[j++] = ts->pn;
        memcpy(v + j, ts->pps, ts->pn);
        if (!avc_config(t, (Span){v, j + ts->pn}) || !t->frame_ticks90k)
            return "TS requires supported Baseline SPS with fixed timing";
        t->scale = 90000;
    }
    if (!vcl || ts->media.failed ||
        !add_sample(t, (Sample){(uint32_t)off, (uint32_t)(ts->media.n - off), t->frame_ticks90k, (unsigned)sync, 0}))
        return "invalid TS video access unit";
    return NULL;
}
/* One audio PES: its ADTS frames (unprotected AAC-LC, one block each) as samples; the format must not change. */
static const char *audio_pes(Transport *ts, Track *t, Span s) {
    while (s.n) {
        if (s.n < 7 || s.p[0] != 255 || s.p[1] != 0xf1 || (s.p[2] >> 6) != 1 || (s.p[6] & 3))
            return "one raw AAC-LC block per unprotected MPEG-4 ADTS frame required";
        unsigned index = (s.p[2] >> 2) & 15, channel = ((s.p[2] & 1) << 2) | (s.p[3] >> 6);
        const unsigned rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                  22050, 16000, 12000, 11025, 8000,  7350};
        if (index >= 13 || rates[index] > 48000 || !channel || channel > 2)
            return "unsupported ADTS rate or channel layout";
        if (t->rate && (t->rate != rates[index] || t->channels != channel))
            return "ADTS format changed";
        t->rate = t->scale = rates[index];
        t->channels = channel;
        ts->asc[0] = (uint8_t)(0x10 | (index >> 1));
        ts->asc[1] = (uint8_t)((index << 7) | (channel << 3));
        t->config = (Span){ts->asc, 2};
        unsigned length = ((s.p[3] & 3) << 11) | (s.p[4] << 3) | (s.p[5] >> 5);
        Span frame;
        if (length <= 7 || !take(&s, length, &frame))
            return "incomplete ADTS frame";
        size_t off = ts->media.n;
        put(&ts->media, frame.p + 7, frame.n - 7);
        if (ts->media.failed || !add_sample(t, (Sample){(uint32_t)off, (uint32_t)frame.n - 7, 1024, 1, 0}))
            return "audio clip limit";
    }
    return NULL;
}
/* A complete PES of a stream, to video_pes or audio_pes. */
static const char *consume_pes(Transport *ts, TSStream *st) {
    Span s = {st->pes.p, st->pes.n};
    if (!s.n)
        return "empty PES";
    if (s.n < 14 || s.p[0] || s.p[1] || s.p[2] != 1 ||
        (st->video ? (s.p[3] & 0xf0) != 0xe0 : (s.p[3] & 0xe0) != 0xc0) || (s.p[6] & 0xf0) != 0x80 ||
        (s.p[7] != 0x80 && s.p[7] != 0xc0))
        return "invalid or unsupported PES header";
    unsigned plen = be16(s.p + 4), mode = s.p[7] >> 6, h = s.p[8];
    if ((plen && plen + 6 != s.n) || (!plen && !st->video) || h < (mode == 3 ? 10 : 5) || 9u + h >= s.n)
        return "invalid PES length";
    uint64_t pts, dts = 0;
    if (!timestamp(s.p + 9, mode, &pts) || (mode == 3 && (!timestamp(s.p + 14, 1, &dts) || dts != pts)))
        return "reordered or invalid PES timestamps";
    Track *t = st->track;
    if (!t->count)
        st->first_pts = pts;
    uint32_t prior = t->duration;
    Span payload = {s.p + 9 + h, s.n - 9 - h};
    const char *e = st->video ? video_pes(ts, t, payload) : audio_pes(ts, t, payload);
    if (e)
        return e;
    uint64_t elapsed = (pts - st->first_pts) & ((UINT64_C(1) << 33) - 1), expected = (uint64_t)prior * 90000 / t->scale;
    if (elapsed + 1 < expected || elapsed > expected + 1)
        return "discontinuous PES timeline";
    st->pes.n = 0;
    return NULL;
}
/* A single-program MPEG-2 TS clip as a progressive movie: 188-byte packets, PAT and PMT, the PES of each stream. */
static const char *transport_movie(Span src, uint8_t **out, size_t *size) {
    Transport ts = {0};
    const char *err = NULL;
    if (src.n % 188)
        return "partial TS packet";
    for (size_t i = 0; i < src.n && !err; i += 188) {
        const uint8_t *p = src.p + i;
        int start = !!(p[1] & 0x40);
        unsigned id = be16(p + 1) & 8191, ctrl = (p[3] >> 4) & 3, cc = p[3] & 15;
        if (p[0] != 0x47 || (p[1] & 0x80) || (p[3] & 0xc0) || !ctrl) {
            err = "invalid or scrambled TS packet";
            break;
        }
        if (id == 8191)
            continue;
        Span s = {p + 4, 184}, skip;
        if (ctrl & 2) {
            unsigned n = s.p[0];
            if (!take(&s, n + 1, &skip) || (n && (skip.p[1] & 0x80))) {
                err = "invalid or discontinuous TS adaptation";
                break;
            }
        }
        if (!(ctrl & 1))
            continue;
        if (!id || (ts.program && id == ts.pmt_pid)) {
            err = program_table(&ts, id, s, start);
            continue;
        }
        TSStream *st = NULL;
        for (unsigned k = 0; k < ts.streams; k++)
            if (ts.stream[k].pid == id)
                st = &ts.stream[k];
        if (!st)
            continue;
        if (st->have_cc && cc != ((st->cc + 1) & 15)) {
            err = "TS continuity counter mismatch";
            break;
        }
        st->cc = cc;
        st->have_cc = 1;
        if (start && st->started)
            err = consume_pes(&ts, st);
        if (start)
            st->started = 1;
        if (!st->started)
            err = "incomplete initial PES";
        if (err)
            break;
        put(&st->pes, s.p, s.n);
        if (st->pes.failed)
            err = "PES size limit";
    }
    for (unsigned i = 0; i < ts.streams && !err; i++)
        err = consume_pes(&ts, &ts.stream[i]);
    if (!err && !ts.streams)
        err = "missing PAT/PMT";
    if (!err && ts.streams == 2 && ts.stream[0].first_pts != ts.stream[1].first_pts)
        err = "unmatched audio and video start times";
    if (!err) {
        ts.m.source = (Span){ts.media.p, ts.media.n};
        err = serialize(&ts.m, out, size);
    }
    for (unsigned i = 0; i < 2; i++) {
        free(ts.m.tracks[i].samples);
        free(ts.stream[i].pes.p);
    }
    free(ts.media.p);
    return err;
}

const char *pt_qt_movie(const uint8_t *input, size_t n, uint8_t **out, size_t *size) {
    if (!out || !size)
        return "missing destination";
    *out = NULL;
    *size = 0;
    if (!input || !n || n > INPUT_MAX)
        return "clip must fit within 64 MiB";
    if (input[0] == 0x47)
        return transport_movie((Span){input, n}, out, size);
    Movie m = {.source = {input, n}};
    Span top = m.source;
    const char *err = NULL;
    int ready = 0, saw_fragment = 0;
    while (top.n && !err) {
        size_t at = n - top.n;
        Box b;
        if (!next(&top, &b)) {
            err = "invalid top-level box";
            break;
        }
        if (is(b, "ftyp") || is(b, "styp") || is(b, "sidx") || is(b, "free") || is(b, "mfra"))
            continue;
        if (is(b, "moov") && !ready) {
            err = init_movie(&m, b.data);
            ready = !err;
            continue;
        }
        if (!is(b, "moof") || !ready) {
            err = "expected movie fragment after init";
            break;
        }
        Box media;
        if (!next(&top, &media) || !is(media, "mdat")) {
            err = "fragment must be followed by media data";
            break;
        }
        size_t first = (size_t)(media.data.p - input), end = first + media.data.n;
        Span moof = b.data;
        unsigned trafs = 0;
        while (moof.n && !err) {
            Box child;
            if (!next(&moof, &child))
                err = "invalid movie fragment";
            else if (is(child, "traf")) {
                err = fragment(&m, child.data, at, first, end);
                trafs++;
            } else if (!is(child, "mfhd"))
                err = "unsupported movie fragment metadata";
        }
        if (!trafs && !err)
            err = "empty movie fragment";
        saw_fragment = 1;
    }
    if (!err)
        err = saw_fragment ? serialize(&m, out, size) : "missing media fragments";
    for (unsigned i = 0; i < 2; i++)
        free(m.tracks[i].samples);
    return err;
}

/* One byte range over an immutable representation, RFC 9110 section 14. */
static int decimal(const char **s, size_t *value) {
    size_t n = 0;
    if (**s < '0' || **s > '9')
        return 0;
    do {
        unsigned digit = (unsigned)(*(*s)++ - '0');
        if (n > (SIZE_MAX - digit) / 10)
            n = SIZE_MAX;
        else
            n = n * 10 + digit;
    } while (**s >= '0' && **s <= '9');
    *value = n;
    return 1;
}
int pt_qt_range(const char *header, size_t size, size_t *first, size_t *length) {
    *first = 0;
    *length = size;
    if (!header)
        return 200;
    if (strncmp(header, "bytes=", 6) != 0)
        return 200; /* An unsupported unit is ignored. */
    const char *s = header + 6;
    size_t last;
    if (!size)
        return 416;
    if (*s == '-') {
        s++;
        if (!decimal(&s, &last) || *s || !last)
            return 416;
        if (last < size)
            *first = size - last;
    } else {
        if (!decimal(&s, first) || *s++ != '-' || *first >= size)
            return 416;
        last = size - 1;
        if (*s && (!decimal(&s, &last) || *s || last < *first))
            return 416;
        if (last < size - 1)
            size = last + 1;
    }
    *length = size - *first;
    return 206;
}
