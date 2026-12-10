/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_WEB_H
#define PT_WEB_H
#include <stddef.h>
#include <stdint.h>
/* Web gateway for the guest's old browsers (web_macos.m): listens on 127.0.0.1 and returns the port, 0 when unavailable.
 * net_user.c sends the guest's port-80 connections there. */
uint16_t pt_web_start(void);
/* Guest request head, split in place (web.c, portable). */
enum {
    PT_WEB_HEADERS = 64,
    PT_WEB_HEAD = 65536
};
typedef struct {
    char *method, *target, *version;
    unsigned headers;
    char *name[PT_WEB_HEADERS], *value[PT_WEB_HEADERS];
} PtWebRequest;
/* head: n bytes ending with the blank line. 0, or EINVAL for a malformed head, E2BIG for too many headers. */
int pt_web_parse(char *head, size_t n, PtWebRequest *);
const char *pt_web_header(const PtWebRequest *, const char *name); /* case-insensitive; NULL when absent */
/* An HTTP page's body: every https:// (also JSON-escaped https:\/\/) becomes http://, in place; returns the new length. */
size_t pt_web_downgrade(uint8_t *bytes, size_t n);
/* The guest browser, by its User-Agent: which edits its pages get. */
enum {
    PT_WEB_MAC_IE5 = -1, /* Tasman; Classic/OS X Mac user agent */
    PT_WEB_LEGACY, /* Safari 2-3 and other old browsers */
    PT_WEB_SAFARI4, /* Tiger after its updates */
    PT_WEB_SAFARI5 /* Leopard after its updates */
};
int pt_web_profile(const char *user_agent);
/* An HTML page for an old browser whose scripts will not run modern sites' code: <noscript> content shown (unless it
 * redirects), and an <img> that only a script would fill (data-src, data-lazy-src, data-original, or srcset alone) gets
 * that address as src. A new malloc'd buffer (*out bytes), or NULL when memory runs out. */
uint8_t *pt_web_html(const uint8_t *bytes, size_t n, int profile, size_t *out);

/* Antikythera: pages the Mac's own WebKit loads, runs and lays out, written again for the old browser
 * (antikythera_macos.m, src/antikythera/mirror.js). The gateway's own addresses live under /_pt/ on whatever host the page has. */
enum {
    PT_WEB_PASS, /* not a page: fetched and passed on as before */
    PT_WEB_PAGE, /* a GET that may be a page: rendered on the Mac if the site answers with HTML */
    PT_WEB_LIVE, /* POST /_pt/l/SID: same-document updates for the visible page */
    PT_WEB_POST, /* POST /_pt/f/SID: what the user did in the old page */
    PT_WEB_RASTER, /* GET /_pt/r/SID/GEN/NODE.png: a vector drawing of the page as PNG */
    PT_WEB_CLIENT, /* GET /_pt/client.js */
    PT_WEB_GIF, /* GET /_pt/t.gif, /_pt/play.gif: the transparent pixel under click areas */
    PT_WEB_WIDTH, /* GET /_pt/w/WIDTH?u=ADDRESS: the old browser's window width, then back to the address */
    PT_WEB_MEDIA, /* GET/HEAD /_pt/m/SID/GEN/NODE: captured movie of this snapshot */
    PT_WEB_BAD /* under /_pt/ and none of these */
};
typedef struct {
    int kind;
    char sid[17]; /* 1-16 hex digits */
    unsigned gen, node, width;
    char back[2048]; /* PT_WEB_WIDTH: the address to return to, unescaped; "" when absent or too long */
} PtWebRoute;
int pt_web_route(const PtWebRequest *, PtWebRoute *); /* returns kind */
/* The old browser's form post (application/x-www-form-urlencoded, untrusted) as JSON for mirror.js's act():
 * {"g":N,"sx":N,"sy":N,"fields":{"12":"text",...},"checks":[5,...],"click":{"id":7,"x":1,"y":2},"event":["change",12]}
 * - "click" and "event" only when posted. Text is made valid UTF-8. malloc'd; NULL when memory runs out. */
char *pt_web_post_json(const uint8_t *body, size_t n);
/* The Mac's half (antikythera_macos.m). PT_ANTIKYTHERA=1 turns Antikythera on; without it the gateway is as it was. */
int pt_web_local_host(const char *host); /* web_macos.m: the name is the Mac itself (loopback, any address) */
int pt_web_render_on(void);
int pt_web_form_length(const PtWebRequest *q, size_t *length);
const uint8_t *pt_web_client(size_t *n);
int pt_web_page(const char *url, int profile, uint8_t **html, size_t *n, char **moved);
int pt_web_post(const char *sid, const char *authority, const char *json, char **location);
int pt_web_poll(const char *sid, const char *authority, const char *json, uint8_t **xml, size_t *length);
int pt_web_raster(const char *sid, const char *authority, unsigned gen, unsigned node, uint8_t **png, size_t *n);
#endif
