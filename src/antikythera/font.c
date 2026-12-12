/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The system font decoder supplies expanded sfnt tables. Keep glyph indices stable
 * so a composite or a kerning pair can still reference the original index. */
#include "font.h"
#include <CoreText/CoreText.h>
#include <stdlib.h>
#include <string.h>

enum {
    FONT_LIMIT = 2 << 20,
    MAX_CHARS = 256,
    MAX_GLYPHS = 16384
};
static uint16_t u16(const uint8_t *p) {
    return (uint16_t)p[0] << 8 | p[1];
}
static uint32_t u32(const uint8_t *p) {
    return (uint32_t)u16(p) << 16 | u16(p + 2);
}
static void p16(uint8_t *p, uint16_t v) {
    p[0] = v >> 8;
    p[1] = v;
}
static void p32(uint8_t *p, uint32_t v) {
    p16(p, v >> 16);
    p16(p + 2, v);
}

/* Bound both the reconstructed table lengths and the stream fed to the decoder.
 * The envelope size alone does not bound a transformed WOFF2 table. */
static int base128(const uint8_t *in, size_t len, size_t *at, size_t *out) {
    size_t v = 0;
    for (unsigned i = 0; i < 5 && *at < len; i++) {
        unsigned b = in[(*at)++];
        if ((!i && b == 128) || v > (FONT_LIMIT >> 7))
            return 0;
        v = v * 128 + (b & 127);
        if (!(b & 128)) {
            *out = v;
            return v <= FONT_LIMIT;
        }
    }
    return 0;
}
/* Whether the input is a WOFF, a WOFF2 or a TrueType sfnt (version 1.0, 1-128 tables inside it) of at most FONT_LIMIT
 * bytes. */
static int envelope(const uint8_t *in, size_t len) {
    if (len < 12 || len > FONT_LIMIT)
        return 0;
    int w1 = !memcmp(in, "wOFF", 4), w2 = !memcmp(in, "wOF2", 4);
    if (!w1 && !w2) {
        unsigned n = u16(in + 4);
        if (u32(in) != 0x10000 || !n || n > 128 || 12 + 16 * n > len)
            return 0;
        size_t sum = 0;
        for (unsigned i = 0; i < n; i++) {
            uint32_t off = u32(in + 12 + 16 * i + 8), size = u32(in + 12 + 16 * i + 12);
            if (off > len || size > len - off || size > FONT_LIMIT - sum)
                return 0;
            sum += size;
        }
        return 1;
    }
    if (len < (w2 ? 48u : 44u) || u32(in + 4) != 0x10000 || u32(in + 8) != len || !u16(in + 12) || u16(in + 12) > 128 ||
        u16(in + 14))
        return 0;
    unsigned n = u16(in + 12);
    size_t sfnt_size = 12 + 16 * n, stream_size = 0, at = 48;
    if (w1 && len < 44 + 20 * n)
        return 0;
    for (unsigned i = 0; i < n; i++) {
        size_t source, expanded;
        if (w1) {
            const uint8_t *entry = in + 44 + 20 * i;
            size_t off = u32(entry + 4);
            source = u32(entry + 8);
            expanded = u32(entry + 12);
            if (off > len || source > len - off || source > expanded)
                return 0;
        } else {
            if (at == len)
                return 0;
            unsigned tag = in[at] & 63, version = in[at++] >> 6;
            int outlines = tag == 10 || tag == 11;
            if (tag == 63) {
                if (len - at < 4)
                    return 0;
                outlines = !memcmp(in + at, "glyf", 4) || !memcmp(in + at, "loca", 4);
                at += 4;
            }
            if (!base128(in, len, &at, &expanded))
                return 0;
            source = expanded;
            if ((outlines ? version != 3 : version != 0) && !base128(in, len, &at, &source))
                return 0;
        }
        if (source > FONT_LIMIT - stream_size || expanded > FONT_LIMIT)
            return 0;
        stream_size += source;
        size_t padded = (expanded + 3) & ~(size_t)3;
        if (padded > FONT_LIMIT - sfnt_size)
            return 0;
        sfnt_size += padded;
    }
    return sfnt_size == u32(in + 16) && (!w2 || u32(in + 20) <= len - at);
}

struct table {
    char tag[5];
    CFDataRef ref;
    const uint8_t *p;
    size_t n;
};
struct outlines {
    const uint8_t *loca, *glyf;
    unsigned count, wide;
    size_t length;
    uint8_t *state;
};
static uint32_t offset(const struct outlines *g, unsigned i) {
    return g->wide ? u32(g->loca + 4 * i) : 2u * u16(g->loca + 2 * i);
}
/* Glyph i and the components of a composite glyph (to depth 32) marked to keep; 0 for a glyph that is out of range,
 * malformed or part of a cycle. */
static int keep(struct outlines *g, unsigned i, unsigned depth) {
    if (i >= g->count || depth > 32 || g->state[i] == 1)
        return 0;
    if (g->state[i] == 2)
        return 1;
    uint32_t a = offset(g, i), b = offset(g, i + 1);
    if (b > g->length || a > b || (a < b && b - a < 10))
        return 0;
    g->state[i] = 1;
    if (a < b && (int16_t)u16(g->glyf + a) < 0) {
        if (u16(g->glyf + a) != 0xffff)
            return 0;
        size_t at = a + 10;
        unsigned flags;
        do {
            if (b - at < 4)
                return 0;
            flags = u16(g->glyf + at);
            if (!keep(g, u16(g->glyf + at + 2), depth + 1))
                return 0;
            at += 4 + ((flags & 1) ? 4 : 2);
            at += (flags & 8) ? 2 : (flags & 64) ? 4 : (flags & 128) ? 8 : 0;
            if (at > b)
                return 0;
        } while (flags & 32);
        if ((flags & 256) && (b - at < 2 || u16(g->glyf + at) > b - at - 2))
            return 0;
    }
    g->state[i] = 2;
    return 1;
}
/* The sfnt checksum: the sum of the data as big-endian 32-bit words. */
static uint32_t sum32(const uint8_t *p, size_t n) {
    uint32_t s = 0;
    for (size_t i = 0; i < n; i++)
        s += (uint32_t)p[i] << (24 - 8 * (i % 4));
    return s;
}
/* searchRange, entrySelector and rangeShift for n entries of `unit` bytes (the table directory, cmap format 4). */
static void search_header(uint8_t *p, unsigned n, unsigned unit) {
    unsigned power = 1, log = 0;
    while (power * 2 <= n) {
        power *= 2;
        log++;
    }
    p16(p, power * unit);
    p16(p + 2, log);
    p16(p + 4, (n - power) * unit);
}
/* The tables (those with data) as one sfnt: a table directory, each table 4-byte aligned with its checksum, and head's
 * checkSumAdjustment. */
static uint8_t *sfnt(const struct table *t, size_t nt, size_t *length) {
    size_t n = 0, bytes = 0;
    for (size_t i = 0; i < nt; i++)
        if (t[i].n) {
            n++;
            bytes += (t[i].n + 3) & ~(size_t)3;
        }
    size_t at = 12 + 16 * n, total = at + bytes, head = 0;
    if (total > FONT_LIMIT)
        return NULL;
    uint8_t *out = calloc(total, 1);
    if (!out)
        return NULL;
    p32(out, 0x10000);
    p16(out + 4, n);
    search_header(out + 6, n, 16);
    size_t entry = 12;
    for (size_t i = 0; i < nt; i++) {
        if (!t[i].n)
            continue;
        memcpy(out + at, t[i].p, t[i].n);
        if (!strcmp(t[i].tag, "head")) {
            head = at;
            memset(out + at + 8, 0, 4);
        }
        memcpy(out + entry, t[i].tag, 4);
        p32(out + entry + 4, sum32(out + at, t[i].n));
        p32(out + entry + 8, at);
        p32(out + entry + 12, t[i].n);
        at += (t[i].n + 3) & ~(size_t)3;
        entry += 16;
    }
    p32(out + head + 8, 0xb1b0afba - sum32(out, total));
    *length = total;
    return out;
}
/* Whether the tag is among the tables CoreText lists for the font. */
static int has_table(CFArrayRef all, const char tag[4]) {
    uint32_t target = u32((const uint8_t *)tag);
    for (CFIndex i = 0; i < CFArrayGetCount(all); i++) {
        if ((uintptr_t)CFArrayGetValueAtIndex(all, i) == target)
            return 1;
    }
    return 0;
}
static int private_char(uint16_t ch) {
    return ch >= 0xe000 && ch <= 0xf8ff;
}
static int simple_char(uint16_t ch) {
    return (ch >= 0x20 && ch <= 0x2ff) || (ch >= 0x370 && ch <= 0x52f) ||
           (ch >= 0x2000 && ch <= 0x206f && ch != 0x200c && ch != 0x200d) || private_char(ch);
}

uint8_t *pt_web_font_subset(const uint8_t *in, size_t len, const uint16_t *chars, size_t count, size_t *size) {
    *size = 0;
    if (!in || !chars || !count || count > MAX_CHARS || !envelope(in, len))
        return NULL;
    int icons = 1;
    for (size_t i = 0; i < count; i++) {
        if (!simple_char(chars[i]) || (i && chars[i] <= chars[i - 1]))
            return NULL;
        if (!private_char(chars[i]))
            icons = 0;
    }

    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, in, len, NULL);
    if (!provider)
        return NULL;
    CGFontRef cg = CGFontCreateWithDataProvider(provider);
    CGDataProviderRelease(provider);
    if (!cg)
        return NULL;
    CFArrayRef tags = CGFontCopyTableTags(cg);
    CTFontRef font = NULL;
    enum {
        OS2,
        CMAP,
        CVT,
        FPGM,
        GASP,
        GLYF,
        HEAD,
        HHEA,
        HMTX,
        KERN,
        LOCA,
        MAXP,
        NAME,
        POST,
        PREP
    };
    struct table t[] = {{.tag = "OS/2"}, {.tag = "cmap"}, {.tag = "cvt "}, {.tag = "fpgm"}, {.tag = "gasp"},
                        {.tag = "glyf"}, {.tag = "head"}, {.tag = "hhea"}, {.tag = "hmtx"}, {.tag = "kern"},
                        {.tag = "loca"}, {.tag = "maxp"}, {.tag = "name"}, {.tag = "post"}, {.tag = "prep"}};
    size_t nt = sizeof t / sizeof t[0];
    uint8_t *result = NULL, *loca = NULL, *glyf = NULL;
    struct outlines g = {0};
    if (!tags)
        goto done;
    for (const char **v = (const char *[]){"COLR", "CPAL", "CBDT", "CBLC", "EBDT", "EBLC", "sbix", "SVG ", "fvar",
                                           "gvar", "CFF ", "CFF2", NULL};
         *v; v++)
        if (has_table(tags, *v))
            goto done;
    /* Preserve shaping by falling back for runs requiring layout tables. Standalone PUA icons use direct mappings. */
    if (!icons && (has_table(tags, "GSUB") || has_table(tags, "GPOS") || has_table(tags, "morx") ||
                   has_table(tags, "mort") || has_table(tags, "kerx") || has_table(tags, "Silf")))
        goto done;
    size_t budget = FONT_LIMIT;
    for (size_t i = 0; i < nt; i++) {
        t[i].ref = CGFontCopyTableForTag(cg, u32((const uint8_t *)t[i].tag));
        if (!t[i].ref)
            continue;
        t[i].n = CFDataGetLength(t[i].ref);
        t[i].p = CFDataGetBytePtr(t[i].ref);
        if (t[i].n > budget)
            goto done;
        budget -= t[i].n;
    }
    if (t[OS2].n < 68 || (u16(t[OS2].p + 8) != 0 && u16(t[OS2].p + 8) != 8) || t[HEAD].n != 54 || t[MAXP].n < 32 ||
        t[HHEA].n < 36 || !t[HMTX].n || !t[NAME].n || t[POST].n < 32 || !t[CMAP].n || !t[GLYF].n)
        goto done;
    g.count = u16(t[MAXP].p + 4);
    g.wide = u16(t[HEAD].p + 50);
    if (!g.count || g.count > MAX_GLYPHS || g.wide > 1 || t[LOCA].n < (g.count + 1) * (g.wide ? 4u : 2u))
        goto done;
    g.loca = t[LOCA].p;
    g.glyf = t[GLYF].p;
    g.length = t[GLYF].n;
    g.state = calloc(g.count, 1);
    if (!g.state || !keep(&g, 0, 0))
        goto done;

    CGGlyph map[MAX_CHARS];
    font = CTFontCreateWithGraphicsFont(cg, 12, NULL, NULL);
    if (!font)
        goto done;
    CTFontGetGlyphsForCharacters(font, chars, map, count);
    unsigned used = 0;
    for (size_t i = 0; i < count; i++)
        if (map[i]) {
            if (!keep(&g, map[i], 0))
                goto done;
            used++;
        }
    if (!used)
        goto done;
    uint8_t cmap[12 + 16 + 8 * (MAX_CHARS + 1)] = {0};
    unsigned seg = used + 1, tab = 16 + 8 * seg;
    p16(cmap + 2, 1);
    p16(cmap + 4, 3);
    p16(cmap + 6, 1);
    p32(cmap + 8, 12);
    uint8_t *c = cmap + 12;
    p16(c, 4);
    p16(c + 2, tab);
    p16(c + 6, seg * 2);
    search_header(c + 8, seg, 2);
    uint8_t *end = c + 14, *start = end + 2 * seg + 2, *delta = start + 2 * seg;
    unsigned j = 0;
    for (size_t i = 0; i <= count; i++) {
        if (i != count && !map[i])
            continue;
        unsigned ch = i == count ? 65535 : chars[i], gid = i == count ? 0 : map[i];
        p16(end + j, ch);
        p16(start + j, ch);
        p16(delta + j, gid - ch);
        j += 2;
    }
    t[CMAP].p = cmap;
    t[CMAP].n = 12 + tab;
    loca = calloc(g.count + 1, 4);
    glyf = malloc(g.length + 1);
    if (!loca || !glyf)
        goto done;
    size_t written = 0;
    for (unsigned i = 0; i < g.count; i++) {
        p32(loca + 4 * i, written);
        if (g.state[i] != 2)
            continue;
        unsigned from = offset(&g, i), n = offset(&g, i + 1) - from;
        if (n > g.length - written)
            goto done;
        memcpy(glyf + written, g.glyf + from, n);
        written += n;
    }
    p32(loca + 4 * g.count, written);
    t[LOCA].p = loca;
    t[LOCA].n = (g.count + 1) * 4;
    t[GLYF].p = glyf;
    t[GLYF].n = written;
    if (!written)
        goto done;
    uint8_t head[54], post[32];
    memcpy(head, t[HEAD].p, 54);
    p16(head + 50, 1);
    t[HEAD].p = head;
    memcpy(post, t[POST].p, 32);
    p32(post, 0x30000);
    t[POST].p = post;
    t[POST].n = 32;
    result = sfnt(t, nt, size);
done:
    for (size_t i = 0; i < nt; i++)
        if (t[i].ref)
            CFRelease(t[i].ref);
    if (font)
        CFRelease(font);
    if (tags)
        CFRelease(tags);
    CGFontRelease(cg);
    free(g.state);
    free(loca);
    free(glyf);
    return result;
}
