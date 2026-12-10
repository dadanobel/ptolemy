/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The portable half of the web gateway (web_macos.m): request-head parsing of untrusted guest bytes and
 * the https:// -> http:// body edit. */
#include "web.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
static char *line(char **at, char *end) { /* next line, NUL-terminated without its CR LF; NULL at the end */
    char *s = *at, *nl = s < end ? memchr(s, '\n', (size_t)(end - s)) : NULL;
    if (!nl)
        return NULL;
    *at = nl + 1;
    if (nl > s && nl[-1] == '\r')
        nl--;
    *nl = 0;
    return s;
}
/* Parses the request line and headers of an HTTP/1.x request from an old browser in the guest. */
int pt_web_parse(char *head, size_t n, PtWebRequest *r) {
    memset(r, 0, sizeof *r);
    if (!head || !n || n > PT_WEB_HEAD || memchr(head, 0, n))
        return EINVAL;
    char *at = head, *end = head + n, *l = line(&at, end);
    if (!l)
        return EINVAL;
    r->method = l;
    char *sp = strchr(l, ' ');
    if (!sp)
        return EINVAL;
    *sp = 0;
    r->target = sp + 1;
    sp = strchr(r->target, ' ');
    if (!sp)
        return EINVAL;
    *sp = 0;
    r->version = sp + 1;
    if (!*r->method || !*r->target || strncmp(r->version, "HTTP/1.", 7))
        return EINVAL;
    for (const char *m = r->method; *m; m++)
        if (*m < 'A' || *m > 'Z')
            return EINVAL; /* GET, POST, HEAD, CONNECT... */
    for (char *h; (h = line(&at, end)) && *h;) {
        char *colon = strchr(h, ':');
        if (!colon || colon == h)
            return EINVAL;
        if (r->headers == PT_WEB_HEADERS)
            return E2BIG;
        *colon = 0;
        char *v = colon + 1;
        while (*v == ' ' || *v == '\t')
            v++;
        r->name[r->headers] = h;
        r->value[r->headers++] = v;
    }
    return 0;
}
const char *pt_web_header(const PtWebRequest *r, const char *name) {
    for (unsigned i = 0; i < r->headers; i++)
        if (!strcasecmp(r->name[i], name))
            return r->value[i];
    return NULL;
}
size_t pt_web_downgrade(uint8_t *b, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        if (n - i >= 8 && !memcmp(b + i, "https://", 8)) {
            memcpy(b + o, "http://", 7);
            o += 7;
            i += 8;
        } else if (n - i >= 10 && !memcmp(b + i, "https:\\/\\/", 10)) {
            memcpy(b + o, "http:\\/\\/", 9);
            o += 9;
            i += 10;
        } else
            b[o++] = b[i++];
    }
    return o;
}
/* The guest browser's profile: Safari 5 (Leopard's, after its updates), Safari 4 (Tiger's) or anything older. */
int pt_web_profile(const char *ua) {
    if (ua && strstr(ua, "MSIE 5.") && (strstr(ua, "Mac_PowerPC") || strstr(ua, "Macintosh") || strstr(ua, "Mac_PPC")))
        return PT_WEB_MAC_IE5;
    if (ua && strstr(ua, "Version/5."))
        return PT_WEB_SAFARI5;
    if (ua && strstr(ua, "Version/4."))
        return PT_WEB_SAFARI4;
    return PT_WEB_LEGACY;
}
static const uint8_t *find_ci(const uint8_t *p, const uint8_t *end, const char *s) { /* case-insensitive, ASCII */
    size_t k = strlen(s);
    for (; (size_t)(end - p) >= k; p++)
        if (!strncasecmp((const char *)p, s, k))
            return p;
    return NULL;
}
typedef struct {
    uint8_t *b;
    size_t n, cap;
} Out;
static int put(Out *o, const void *p, size_t k) {
    if (o->n + k > o->cap) {
        size_t c = o->cap * 2 + k;
        uint8_t *b = realloc(o->b, c);
        if (!b)
            return -1;
        o->b = b;
        o->cap = c;
    }
    memcpy(o->b + o->n, p, k);
    o->n += k;
    return 0;
}
/* One attribute of a tag [p, end): name and value spans; returns the position after it, or NULL at the tag's end. */
static const uint8_t *attribute(const uint8_t *p, const uint8_t *end, const uint8_t **name, size_t *nlen,
                                const uint8_t **value, size_t *vlen) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == '/'))
        p++;
    if (p >= end)
        return NULL;
    *name = p;
    while (p < end && *p != '=' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '/')
        p++;
    *nlen = (size_t)(p - *name);
    *value = NULL;
    *vlen = 0;
    if (p < end && *p == '=') {
        p++;
        if (p < end && (*p == '"' || *p == '\'')) {
            uint8_t q = *p++;
            *value = p;
            while (p < end && *p != q)
                p++;
            *vlen = (size_t)(p - *value);
            if (p < end)
                p++;
        } else {
            *value = p;
            while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
                p++;
            *vlen = (size_t)(p - *value);
        }
    }
    return p;
}
static int named(const uint8_t *n, size_t k, const char *s) {
    return k == strlen(s) && !strncasecmp((const char *)n, s, k);
}
/* <img> whose real address a script would set (data-src, data-lazy-src, data-original, or only srcset): src gets it. */
static int image(Out *o, const uint8_t *tag, const uint8_t *end) { /* tag: "<img", end: its '>' */
    const uint8_t *p = tag + 4, *name, *value, *src = NULL, *lazy = NULL, *set = NULL;
    size_t nlen, vlen, srclen = 0, lazylen = 0, setlen = 0;
    while ((p = attribute(p, end, &name, &nlen, &value, &vlen)))
        if (value && named(name, nlen, "src"))
            src = value, srclen = vlen;
        else if (value && vlen && !lazy &&
                 (named(name, nlen, "data-src") || named(name, nlen, "data-lazy-src") || named(name, nlen, "data-original")))
            lazy = value, lazylen = vlen;
        else if (value && vlen && named(name, nlen, "srcset"))
            set = value, setlen = vlen;
    if (!lazy && set && !src) { /* the first candidate of srcset: "a.jpg 1x, b.jpg 2x" */
        lazy = set;
        while (lazylen < setlen && set[lazylen] != ' ' && set[lazylen] != ',')
            lazylen++;
    }
    if (!lazy)
        return put(o, tag, (size_t)(end - tag));
    if (src) /* the placeholder's value replaced */
        return put(o, tag, (size_t)(src - tag)) || put(o, lazy, lazylen) ||
               put(o, src + srclen, (size_t)(end - src - srclen));
    return put(o, "<img src=\"", 10) || put(o, lazy, lazylen) || put(o, "\"", 1) || put(o, tag + 4, (size_t)(end - tag - 4));
}
uint8_t *pt_web_html(const uint8_t *in, size_t n, int profile, size_t *out) {
    (void)profile; /* the same edits for every profile so far: their scripts do not run on any of them */
    Out o = {malloc(n + 64), 0, n + 64};
    const uint8_t *p = in, *end = in + n;
    if (!o.b)
        return NULL;
    while (p < end) {
        const uint8_t *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) {
            if (put(&o, p, (size_t)(end - p)))
                goto fail;
            break;
        }
        if (put(&o, p, (size_t)(lt - p)))
            goto fail;
        const uint8_t *gt = memchr(lt, '>', (size_t)(end - lt)); /* ponytail: a '>' inside a quoted value ends the tag early; only src is moved, so the worst case is an unedited image */
        if (!gt) {
            if (put(&o, lt, (size_t)(end - lt)))
                goto fail;
            break;
        }
        size_t k = (size_t)(gt - lt);
        if (k >= 4 && !strncasecmp((const char *)lt, "<img", 4) && (lt[4] == ' ' || lt[4] == '\t' || lt[4] == '\n' || lt[4] == '\r')) {
            if (image(&o, lt, gt))
                goto fail;
            p = gt;
            continue;
        }
        if ((k >= 7 && !strncasecmp((const char *)lt, "<script", 7)) || (k >= 6 && !strncasecmp((const char *)lt, "<style", 6))) {
            const uint8_t *close = find_ci(gt, end, lt[1] == 's' || lt[1] == 'S' ? (lt[2] == 'c' || lt[2] == 'C' ? "</script" : "</style") : "</script");
            const uint8_t *stop = close ? close : end; /* scripts and styles pass unedited (markup in their strings stays) */
            if (put(&o, lt, (size_t)(stop - lt)))
                goto fail;
            p = stop;
            if (!close)
                break;
            const uint8_t *cgt = memchr(close, '>', (size_t)(end - close));
            if (put(&o, close, (size_t)((cgt ? cgt + 1 : end) - close)))
                goto fail;
            p = cgt ? cgt + 1 : end;
            continue;
        }
        if (k == 9 && !strncasecmp((const char *)lt, "<noscript", 9)) { /* unwrapped, unless it redirects ("enable JavaScript" pages) */
            const uint8_t *close = find_ci(gt, end, "</noscript>");
            const uint8_t *refresh = close ? find_ci(gt, close, "http-equiv") : NULL;
            if (close && !refresh) {
                p = gt + 1;
                continue;
            }
            if (close) { /* kept whole, with its closing tag */
                const uint8_t *cgt = memchr(close, '>', (size_t)(end - close));
                const uint8_t *stop = cgt ? cgt + 1 : end;
                if (put(&o, lt, (size_t)(stop - lt)))
                    goto fail;
                p = stop;
                continue;
            }
        }
        if (k == 10 && !strncasecmp((const char *)lt, "</noscript", 10)) {
            p = gt + 1;
            continue;
        }
        if (put(&o, lt, k))
            goto fail;
        p = gt;
    }
    *out = o.n;
    return o.b;
fail:
    free(o.b);
    return NULL;
}

/* --- Antikythera: the gateway's own addresses and the old browser's post (web.h) --- */
static const char *path_of(const char *target) { /* the path of a request target, absolute form or not */
    if (!strncasecmp(target, "http://", 7)) {
        const char *p = strchr(target + 7, '/');
        return p ? p : "/";
    }
    return target;
}
static int number(const char **at, unsigned max, unsigned *out) { /* decimal digits, at least one, at most max */
    const char *p = *at;
    unsigned long v = 0;
    if (*p < '0' || *p > '9')
        return 0;
    for (; *p >= '0' && *p <= '9'; p++)
        if ((v = v * 10 + (unsigned)(*p - '0')) > max)
            return 0;
    *out = (unsigned)v;
    *at = p;
    return 1;
}
static int hexval(int c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
static int session(const char **at, char sid[17]) { /* 1-16 hex digits, lower case kept as sent */
    unsigned n = 0;
    for (const char *p = *at; hexval(*p) >= 0; p++) {
        if (n == 16)
            return 0;
        sid[n++] = *p;
    }
    sid[n] = 0;
    *at += n;
    return n > 0;
}
static size_t unescape(const char *in, size_t n, char *out, size_t cap, int plus) { /* %XX (and + as space); NUL never */
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        int c = (unsigned char)in[i];
        if (c == '%' && i + 2 < n && hexval(in[i + 1]) >= 0 && hexval(in[i + 2]) >= 0) {
            c = hexval(in[i + 1]) * 16 + hexval(in[i + 2]);
            i += 2;
        } else if (c == '+' && plus)
            c = ' ';
        out[o++] = c ? (char)c : ' ';
    }
    out[o] = 0;
    return o;
}
int pt_web_route(const PtWebRequest *q, PtWebRoute *r) {
    memset(r, 0, sizeof *r);
    const char *path = path_of(q->target);
    int get = !strcmp(q->method, "GET");
    if (strncmp(path, "/_pt/", 5)) {
        /* A page, perhaps: a GET that says it takes HTML, or says nothing useful (Internet Explorer sends star-slash-star for everything) and does
         * not name a file that cannot be one. What the site answers decides (web_macos.m). */
        static const char *const not_page[] = {"js", "css", "png", "jpg", "jpeg", "gif", "ico", "svg", "webp", "avif", "woff", "woff2", "ttf", "otf", "json", "xml",
                                               "rss", "mp4", "m4v", "mov", "mp3", "m4a", "webm", "pdf", "zip", "dmg", "sit", "hqx", "bin", "gz", "txt", "swf", "wasm", "map"};
        const char *accept = pt_web_header(q, "Accept"), *end = path + strcspn(path, "?#"), *dot = end;
        if (!get || pt_web_header(q, "X-Requested-With") || pt_web_header(q, "Range"))
            return r->kind = PT_WEB_PASS;
        while (dot > path && dot[-1] != '.' && dot[-1] != '/')
            dot--;
        if (dot > path && dot[-1] == '.')
            for (unsigned i = 0; i < sizeof not_page / sizeof not_page[0]; i++)
                if (strlen(not_page[i]) == (size_t)(end - dot) && !strncasecmp(dot, not_page[i], (size_t)(end - dot)))
                    return r->kind = PT_WEB_PASS;
        if (accept && !strstr(accept, "text/html") && !strstr(accept, "*/*"))
            return r->kind = PT_WEB_PASS;
        if (accept && !strstr(accept, "text/html") && (strstr(accept, "image/") || strstr(accept, "text/css")))
            return r->kind = PT_WEB_PASS; /* an image or a style sheet asked for by name */
        return r->kind = PT_WEB_PAGE;
    }
    const char *p = path + 5;
    r->kind = PT_WEB_BAD;
    if (!strcmp(q->method, "POST") && (p[0] == 'f' || p[0] == 'l') && p[1] == '/') {
        int kind = p[0] == 'l' ? PT_WEB_LIVE : PT_WEB_POST;
        p += 2;
        if (session(&p, r->sid) && (!*p || *p == '?'))
            r->kind = kind;
    } else if ((get || !strcmp(q->method,"HEAD")) && p[0]=='m' && p[1]=='/') {
        p+=2;
        if (session(&p,r->sid) && *p++=='/' && number(&p,1000000000u,&r->gen) && r->gen &&
            *p++=='/' && number(&p,1000000000u,&r->node) && r->node && !*p)
            r->kind=PT_WEB_MEDIA;
    } else if (!get)
        ;
    else if (!strcmp(p, "client.js"))
        r->kind = PT_WEB_CLIENT;
    else if (!strcmp(p, "t.gif") || !strcmp(p, "play.gif"))
        r->kind = PT_WEB_GIF;
    else if (p[0] == 'r' && p[1] == '/') {
        p += 2;
        if (session(&p, r->sid) && *p++ == '/' && number(&p, 1000000000u, &r->gen) && *p++ == '/' && number(&p, 1000000000u, &r->node) && !strcmp(p, ".png"))
            r->kind = PT_WEB_RASTER;
    } else if (p[0] == 'w' && p[1] == '/') {
        p += 2;
        if (number(&p, 8192, &r->width) && r->width >= 240 && (!*p || *p == '?')) {
            r->kind = PT_WEB_WIDTH;
            if (!strncmp(p, "?u=", 3) && strlen(p + 3) < sizeof r->back) {
                unescape(p + 3, strlen(p + 3), r->back, sizeof r->back, 0);
                if (strncasecmp(r->back, "http://", 7) || strpbrk(r->back, "\r\n")) /* only back to a page, never a header of ours */
                    r->back[0] = 0;
            }
        }
    }
    if (r->kind == PT_WEB_BAD)
        r->sid[0] = 0;
    return r->kind;
}
static int json_text(Out *o, const uint8_t *s, size_t n) { /* a JSON string of valid UTF-8; what is not becomes U+FFFD */
    if (put(o, "\"", 1))
        return -1;
    for (size_t i = 0; i < n;) {
        unsigned c = s[i], k = c < 0x80 ? 1 : c >> 5 == 6 ? 2 : c >> 4 == 14 ? 3 : c >> 3 == 30 ? 4 : 0;
        uint32_t u = k == 1 ? c : k == 2 ? c & 31 : k == 3 ? c & 15 : c & 7;
        int ok = k && i + k <= n;
        for (unsigned j = 1; ok && j < k; j++) {
            ok = (s[i + j] & 0xc0) == 0x80;
            u = u << 6 | (s[i + j] & 63);
        }
        ok = ok && !(k == 2 && u < 0x80) && !(k == 3 && (u < 0x800 || (u >= 0xd800 && u <= 0xdfff))) && !(k == 4 && (u < 0x10000 || u > 0x10ffff));
        char e[8];
        if (!ok) {
            if (put(o, "\xef\xbf\xbd", 3))
                return -1;
            i++;
            continue;
        }
        if (c < 0x20 || c == '"' || c == '\\' || c == 0x7f) {
            snprintf(e, sizeof e, "\\u%04x", c);
            if (put(o, e, 6))
                return -1;
        } else if (put(o, s + i, k))
            return -1;
        i += k;
    }
    return put(o, "\"", 1);
}
char *pt_web_post_json(const uint8_t *body, size_t n) {
    if (n > (1u << 20) || (!body && n)) return NULL;
    char auth[33] = "";
    unsigned width=0, revision=0, op=0, node=0, seq=0;
    Out fields = {0}, checks = {0}, all = {0};
    unsigned g = 0, sx = 0, sy = 0, click = 0, cx = 0, cy = 0, event = 0, pairs = 0;
    int bad = 0;
    char *value = malloc(n + 1), name[64], num[160];
    if (!value)
        return NULL;
    size_t i = 0;
    for (; i < n && !bad && pairs < 4096; pairs++) {
        size_t e = i, eq;
        while (e < n && body[e] != '&')
            e++;
        for (eq = i; eq < e && body[eq] != '='; eq++)
            ;
        size_t nl = unescape((const char *)body + i, eq - i, name, sizeof name, 1);
        size_t vl = eq < e ? unescape((const char *)body + eq + 1, e - eq - 1, value, n + 1, 1) : 0;
        const char *d = name + 1;
        unsigned id = 0, v = 0;
        const char *vp = value;
        int numeric = number(&vp, 1000000000u, &v) && !*vp;
        if (!strcmp(name,"auth")) {
            if (auth[0] || vl != 32 || strspn(value,"0123456789abcdefABCDEF") != 32) bad=1;
            else memcpy(auth,value,33);
        } else if (!strcmp(name,"width") && numeric && v>=240 && v<=8192) width=v;
        else if (!strcmp(name,"rev") && numeric) revision=v;
        else if (!strcmp(name,"op") && numeric && v<=4) op=v;
        else if (!strcmp(name,"node") && numeric) node=v;
        else if (!strcmp(name,"seq") && numeric) seq=v;
        else if (!strcmp(name, "g") && numeric)
            g = v;
        else if (!strcmp(name, "sx") && numeric)
            sx = v;
        else if (!strcmp(name, "sy") && numeric)
            sy = v;
        else if (!strcmp(name, "e")) {
            vp = vl >= 7 ? value + 7 : value;
            if (!strncmp(value, "change:", 7) && number(&vp, 1000000000u, &v) && !*vp)
                event = v;
        } else if (nl > 1 && number(&d, 1000000000u, &id) && id) {
            if (name[0] == 'n' && !*d) {
                snprintf(num, sizeof num, "%s\"%u\":", fields.n ? "," : "", id);
                bad = put(&fields, num, strlen(num)) || json_text(&fields, (const uint8_t *)value, vl);
            } else if (name[0] == 'k' && !*d) {
                snprintf(num, sizeof num, "%s%u", checks.n ? "," : "", id);
                bad = put(&checks, num, strlen(num));
            } else if (name[0] == 'c' && (!strcmp(d, ".x") || !strcmp(d, ".y")) && numeric && v < 100000) {
                click = id;
                *(d[1] == 'x' ? &cx : &cy) = v;
            }
        }
        i = e + 1;
    }
    if (i<n) bad=1;
    free(value);
    snprintf(num, sizeof num, "{\"g\":%u,\"sx\":%u,\"sy\":%u,\"fields\":{", g, sx, sy);
    bad = bad || put(&all, num, strlen(num)) || (fields.n && put(&all, fields.b, fields.n)) || put(&all, "},\"checks\":[", 12) || (checks.n && put(&all, checks.b, checks.n)) || put(&all, "]", 1);
    if (!bad && auth[0]) {
        snprintf(num,sizeof num,",\"auth\":\"%s\",\"width\":%u,\"rev\":%u",auth,width,revision);
        bad=put(&all,num,strlen(num));
    }
    if (!bad && op && seq) {
        snprintf(num,sizeof num,",\"op\":%u,\"node\":%u,\"seq\":%u",op,node,seq);
        bad=put(&all,num,strlen(num));
    }
    if (!bad && click) {
        snprintf(num, sizeof num, ",\"click\":{\"id\":%u,\"x\":%u,\"y\":%u}", click, cx, cy);
        bad = put(&all, num, strlen(num));
    }
    if (!bad && event) {
        snprintf(num, sizeof num, ",\"event\":[\"change\",%u]", event);
        bad = put(&all, num, strlen(num));
    }
    bad = bad || put(&all, "}", 2); /* with its NUL */
    free(fields.b);
    free(checks.b);
    if (bad) {
        free(all.b);
        return NULL;
    }
    return (char *)all.b;
}

/* Internal forms have one unambiguous length, encoding and authority. */
int pt_web_form_length(const PtWebRequest *q, size_t *length) {
    const char *cl=pt_web_header(q,"Content-Length"), *ct=pt_web_header(q,"Content-Type");
    const char *type="application/x-www-form-urlencoded";
    if (!cl || !ct || strncasecmp(ct,type,strlen(type)) || pt_web_header(q,"Transfer-Encoding")) return 0;
    ct += strlen(type);
    if (*ct) {
        if (*ct++ != ';') return 0;
        ct += strspn(ct," \t");
        if (strcasecmp(ct,"charset=utf-8") && strcasecmp(ct,"charset=\"utf-8\"")) return 0;
    }
    const char *unique[]={"Host","Content-Length","Content-Type","Origin","Referer"};
    for (unsigned j=0;j<sizeof unique/sizeof *unique;j++) {
        unsigned seen=0;
        for (unsigned i=0;i<q->headers;i++)
            if (!strcasecmp(q->name[i],unique[j]) && ++seen>1) return 0;
        if (j==0 && !seen) return 0;
    }
    unsigned size;
    if (!number(&cl,1u<<20,&size) || *cl || !size) return 0;
    *length=size;
    return 1;
}
