/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "web.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int parse(const char *text, PtWebRequest *r) {
    static char b[PT_WEB_HEAD];
    size_t n = strlen(text);
    memcpy(b, text, n);
    return pt_web_parse(b, n, r);
}
int main(void) {
    PtWebRequest r;
    assert(!parse("GET /a?b=1 HTTP/1.1\r\nHost: example.com\r\nuser-agent:  Safari/412\r\n\r\n", &r));
    assert(!strcmp(r.method, "GET") && !strcmp(r.target, "/a?b=1") && !strcmp(r.version, "HTTP/1.1") && r.headers == 2);
    assert(!strcmp(pt_web_header(&r, "HOST"), "example.com") &&
           !strcmp(pt_web_header(&r, "User-Agent"), "Safari/412") && !pt_web_header(&r, "Cookie"));
    assert(!parse("GET http://example.com/ HTTP/1.0\n\n", &r) && !strcmp(r.target, "http://example.com/") &&
           !r.headers);
    assert(parse("GET / HTTP/2\r\n\r\n", &r) == EINVAL && parse("GET /\r\n\r\n", &r) == EINVAL &&
           parse(" / HTTP/1.1\r\n\r\n", &r) == EINVAL && parse("get / HTTP/1.1\r\n\r\n", &r) == EINVAL);
    assert(parse("GET / HTTP/1.1\r\nno colon\r\n\r\n", &r) == EINVAL &&
           parse("GET / HTTP/1.1\r\n: v\r\n\r\n", &r) == EINVAL);
    char many[PT_WEB_HEAD] = "GET / HTTP/1.1\r\n";
    for (unsigned i = 0; i <= PT_WEB_HEADERS; i++)
        strcat(many, "X: y\r\n");
    strcat(many, "\r\n");
    assert(parse(many, &r) == E2BIG);
    char nul[] = "GET / HTTP/1.1\r\nA: b\0c\r\n\r\n";
    assert(pt_web_parse(nul, sizeof nul - 1, &r) == EINVAL);
    uint8_t page[] = "<a href=\"https://a.org/x\">https://https://</a>{\"u\":\"https:\\/\\/b.org\"} https:/";
    size_t n = pt_web_downgrade(page, sizeof page - 1);
    const char *want = "<a href=\"http://a.org/x\">http://http://</a>{\"u\":\"http:\\/\\/b.org\"} https:/";
    assert(n == strlen(want) && !memcmp(page, want, n));
    assert(pt_web_profile("Mozilla/4.0 (compatible; MSIE 5.17; Mac_PowerPC)") == PT_WEB_MAC_IE5);
    assert(pt_web_profile("Mozilla/4.0 (compatible; MSIE 5.5; Windows NT)") == PT_WEB_LEGACY);
    assert(pt_web_profile("Mozilla/5.0 (Macintosh; U; PPC Mac OS X 10_5_8; en-us) AppleWebKit/534.59.10 (KHTML, like Gecko) Version/5.1.10 Safari/534.59.10") == PT_WEB_SAFARI5 &&
           pt_web_profile("Mozilla/5.0 (Macintosh; U; PPC Mac OS X 10_4_11; en) AppleWebKit/531.22.7 (KHTML, like Gecko) Version/4.1.3 Safari/531.22.7") == PT_WEB_SAFARI4 &&
           pt_web_profile("Mozilla/5.0 (Macintosh; U; PPC Mac OS X; en) AppleWebKit/412 (KHTML, like Gecko) Safari/412") == PT_WEB_LEGACY &&
           pt_web_profile(NULL) == PT_WEB_LEGACY);
    static const char *html[][2] = {
        {"<p><IMG class=a src=\"blank.gif\" data-src=\"/real.jpg\" alt=x></p>", "<p><IMG class=a src=\"/real.jpg\" data-src=\"/real.jpg\" alt=x></p>"},
        {"<img data-lazy-src='a.png' width=3>", "<img src=\"a.png\" data-lazy-src='a.png' width=3>"},
        {"<img srcset=\"s.jpg 1x, l.jpg 2x\">", "<img src=\"s.jpg\" srcset=\"s.jpg 1x, l.jpg 2x\">"},
        {"<img src=\"k.jpg\" srcset=\"l.jpg 2x\">", "<img src=\"k.jpg\" srcset=\"l.jpg 2x\">"},
        {"<img src=k.jpg>", "<img src=k.jpg>"},
        {"a<noscript><img src=\"n.jpg\"></noscript>b", "a<img src=\"n.jpg\">b"},
        {"<NOSCRIPT><meta http-equiv=\"refresh\" content=\"0;url=/nojs\"></NOSCRIPT>", "<NOSCRIPT><meta http-equiv=\"refresh\" content=\"0;url=/nojs\"></NOSCRIPT>"},
        {"<script>var s='<img data-src=\"x\">';</script><img data-src=\"y\">", "<script>var s='<img data-src=\"x\">';</script><img src=\"y\" data-src=\"y\">"},
        {"<style>a<b{}</style><noscript>t</noscript>", "<style>a<b{}</style>t"},
        {"<img data-src=\"z\"", "<img data-src=\"z\""},
        {"<script>unterminated <img data-src=q>", "<script>unterminated <img data-src=q>"},
    };
    for (unsigned i = 0; i < sizeof html / sizeof *html; i++) {
        size_t m = 0;
        uint8_t *o = pt_web_html((const uint8_t *)html[i][0], strlen(html[i][0]), PT_WEB_SAFARI5, &m);
        if (!o || m != strlen(html[i][1]) || memcmp(o, html[i][1], m)) {
            printf("html case %u: got \"%.*s\"\n", i, (int)m, o ? (char *)o : "");
            return 1;
        }
        free(o);
    }
    uint32_t seed = 7; /* random heads: never crash, never read past n (ASan) */
    for (unsigned i = 0; i < 20000; i++) {
        size_t len = 1 + i % 300;
        char *b = malloc(len);
        for (size_t j = 0; j < len; j++) {
            seed = seed * 1664525 + 1013904223;
            b[j] = " :\r\nGET/HTTP1.ab"[seed >> 28];
        }
        (void)pt_web_parse(b, len, &r);
        (void)pt_web_downgrade((uint8_t *)b, len);
        for (size_t j = 0; j < len; j++) {
            seed = seed * 1664525 + 1013904223;
            b[j] = "<>imgsrcdata-=\"' noscript/"[seed % 25];
        }
        size_t m;
        free(pt_web_html((const uint8_t *)b, len, (int)(i % 3), &m));
        free(b);
    }
    { /* Antikythera: the gateway's addresses under /_pt/ and which requests may be pages */
        PtWebRoute w;
        static const struct { const char *head; int kind; } routes[] = {
            {"GET / HTTP/1.1\r\nAccept: text/xml,application/xhtml+xml,text/html;q=0.9,*/*;q=0.5\r\n\r\n", PT_WEB_PAGE},
            {"GET http://example.org/a/b.php?x=1.png HTTP/1.0\r\nAccept: */*\r\n\r\n", PT_WEB_PAGE},
            {"GET /news/today HTTP/1.0\r\n\r\n", PT_WEB_PAGE},
            {"GET /a.b/page HTTP/1.1\r\nAccept: */*\r\n\r\n", PT_WEB_PAGE},
            {"GET /logo.PNG HTTP/1.1\r\nAccept: */*\r\n\r\n", PT_WEB_PASS},
            {"GET /app.js?v=3 HTTP/1.1\r\nAccept: */*\r\n\r\n", PT_WEB_PASS},
            {"GET /photo HTTP/1.1\r\nAccept: image/png,image/*;q=0.8,*/*;q=0.5\r\n\r\n", PT_WEB_PASS},
            {"GET /data HTTP/1.1\r\nAccept: application/json\r\n\r\n", PT_WEB_PASS},
            {"GET /feed HTTP/1.1\r\nAccept: */*\r\nX-Requested-With: XMLHttpRequest\r\n\r\n", PT_WEB_PASS},
            {"GET /film HTTP/1.1\r\nAccept: */*\r\nRange: bytes=0-\r\n\r\n", PT_WEB_PASS},
            {"POST /login HTTP/1.1\r\nAccept: text/html\r\n\r\n", PT_WEB_PASS},
            {"GET /_pt/client.js HTTP/1.1\r\n\r\n", PT_WEB_CLIENT},
            {"GET http://example.org/_pt/t.gif HTTP/1.0\r\n\r\n", PT_WEB_GIF},
            {"GET /_pt/play.gif HTTP/1.0\r\n\r\n", PT_WEB_GIF},
            {"POST /_pt/t.gif HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/f/1a HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"POST /_pt/f/ HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"POST /_pt/f/xyz HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"POST /_pt/f/00112233445566778 HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"POST /_pt/f/1a/x HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/r/1a/3/77.png HTTP/1.0\r\n\r\n", PT_WEB_RASTER},
            {"GET /_pt/r/1a/3/77.gif HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/r/1a/3/.png HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/r/1a/99999999999/7.png HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/m/1a/12 HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/m/1a/2/12 HTTP/1.0\r\n\r\n", PT_WEB_MEDIA},
            {"HEAD /_pt/m/1a/2/12 HTTP/1.0\r\n\r\n", PT_WEB_MEDIA},
            {"POST /_pt/m/1a/2/12 HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/m/1a/0/12 HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/m/1a/12x HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/w/239?u=http%3A//a.org/ HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/w/8193 HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt/ HTTP/1.0\r\n\r\n", PT_WEB_BAD},
            {"GET /_pt HTTP/1.0\r\n\r\n", PT_WEB_PAGE},
        };
        for (unsigned i = 0; i < sizeof routes / sizeof routes[0]; i++) {
            assert(!parse(routes[i].head, &r));
            if (pt_web_route(&r, &w) != routes[i].kind) {
                printf("route %u: %d, wanted %d\n", i, w.kind, routes[i].kind);
                assert(0);
            }
            assert(w.kind != PT_WEB_BAD || !w.sid[0]);
        }
        assert(!parse("POST http://example.org/_pt/f/00ffAB12 HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_POST && !strcmp(w.sid, "00ffAB12"));
        assert(!parse("POST /_pt/f/0123456789abcdef HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_POST && strlen(w.sid) == 16);
        assert(!parse("GET /_pt/r/c0de/12/345.png HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_RASTER && !strcmp(w.sid, "c0de") && w.gen == 12 && w.node == 345);
        assert(!parse("GET /_pt/m/c0de/7/9 HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_MEDIA && w.gen == 7 && w.node == 9 && !strcmp(w.sid, "c0de"));
        assert(!parse("GET /_pt/w/1264?u=http%3A//example.org/a%20b%3Fq%3D1 HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_WIDTH && w.width == 1264 &&
               !strcmp(w.back, "http://example.org/a b?q=1"));
        assert(!parse("GET /_pt/w/800?u=http%3A//a.org/a+b HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_WIDTH && !strcmp(w.back, "http://a.org/a+b"));
        assert(!parse("GET /_pt/w/240 HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_WIDTH && w.width == 240 && !w.back[0]);
        /* back only to a page over the gateway, and never with a line break (a header of ours) in it */
        assert(!parse("GET /_pt/w/800?u=javascript%3Aalert(1) HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_WIDTH && !w.back[0]);
        assert(!parse("GET /_pt/w/800?u=http%3A//a.org/%0d%0aSet-Cookie%3A%20x HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_WIDTH && !w.back[0]);
        assert(!parse("GET /_pt/w/800?u=http%3A//a.org/%0a HTTP/1.0\r\n\r\n", &r) && pt_web_route(&r, &w) == PT_WEB_WIDTH && !w.back[0]);
    }
    { /* the old browser's post as JSON for the Mac's page */
        static const struct { const char *post, *json; } posts[] = {
            {"g=7&e=&sx=0&sy=412&n12=buy+olives%21&n15=2&k9=1&c31.x=14&c31.y=6",
             "{\"g\":7,\"sx\":0,\"sy\":412,\"fields\":{\"12\":\"buy olives!\",\"15\":\"2\"},\"checks\":[9],\"click\":{\"id\":31,\"x\":14,\"y\":6}}"},
            {"g=1&e=change%3A9&k9=1&k10=1", "{\"g\":1,\"sx\":0,\"sy\":0,\"fields\":{},\"checks\":[9,10],\"event\":[\"change\",9]}"},
            {"", "{\"g\":0,\"sx\":0,\"sy\":0,\"fields\":{},\"checks\":[]}"},
            {"n3=%22%5C%0A%3C%2Fscript%3E&n4=%D0%9F%D1%82%D0%BE%D0%BB%D0%B5%D0%BC%D0%B5%D0%B9",
             "{\"g\":0,\"sx\":0,\"sy\":0,\"fields\":{\"3\":\"\\u0022\\u005c\\u000a</script>\",\"4\":\"\xd0\x9f\xd1\x82\xd0\xbe\xd0\xbb\xd0\xb5\xd0\xbc\xd0\xb5\xd0\xb9\"},\"checks\":[]}"},
            /* bytes that are not UTF-8, an overlong form, a surrogate and a NUL: U+FFFD or a space, never raw */
            {"n5=a%FFb%C0%AFc%ED%A0%80d%00e%E2%82", "{\"g\":0,\"sx\":0,\"sy\":0,\"fields\":{\"5\":\"a\xef\xbf\xbd"
                                                     "b\xef\xbf\xbd\xef\xbf\xbd"
                                                     "c\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd"
                                                     "d e\xef\xbf\xbd\xef\xbf\xbd\"},\"checks\":[]}"},
            /* names that are not ours, ids that are not numbers, numbers out of range: left out */
            {"g=x&sx=-1&sy=1e3&n=1&nx=2&n0=3&k7x=1&c8.z=1&c8.x=999999&q=1&e=clicks%3A5&e=change%3A&n8x=no&n07=ok&c9.y=3",
             "{\"g\":0,\"sx\":0,\"sy\":0,\"fields\":{\"7\":\"ok\"},\"checks\":[],\"click\":{\"id\":9,\"x\":0,\"y\":3}}"},
            {"n6=%C3%28%E2%28%A1", "{\"g\":0,\"sx\":0,\"sy\":0,\"fields\":{\"6\":\"\xef\xbf\xbd(\xef\xbf\xbd(\xef\xbf\xbd\"},\"checks\":[]}"},
            {"n1=a=b&&n2&=x&n3=%zz%4", "{\"g\":0,\"sx\":0,\"sy\":0,\"fields\":{\"1\":\"a=b\",\"2\":\"\",\"3\":\"%zz%4\"},\"checks\":[]}"},
        };
        for (unsigned i = 0; i < sizeof posts / sizeof posts[0]; i++) {
            char *j = pt_web_post_json((const uint8_t *)posts[i].post, strlen(posts[i].post));
            if (!j || strcmp(j, posts[i].json)) {
                printf("post %u:\n %s\n %s\n", i, j ? j : "(null)", posts[i].json);
                assert(0);
            }
            free(j);
        }
        uint8_t raw[] = {'n', '1', '=', 0xf0, 0x9f, 0x8c, 0x8d, '&', 'n', '2', '=', 0, 'x'}; /* four-byte UTF-8 as sent; a raw NUL */
        char *j = pt_web_post_json(raw, sizeof raw);
        assert(j && !strcmp(j, "{\"g\":0,\"sx\":0,\"sy\":0,\"fields\":{\"1\":\"\xf0\x9f\x8c\x8d\",\"2\":\" x\"},\"checks\":[]}"));
        free(j);
    }
    puts("PASS: web gateway request heads (origin/absolute form, limits, NUL), https:// downgrade, profiles, HTML edits (lazy images, noscript, scripts kept), fuzzed heads and pages");
    return 0;
}
