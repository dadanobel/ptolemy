/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Antikythera: today's pages for the guest's old browsers, without a newer browser in the guest. The Mac's own WebKit
 * (a WKWebView nobody sees) loads the page, runs its scripts and lays it out; src/antikythera/mirror.js, running in that page,
 * writes it again as HTML 4 and CSS 2 with every box and line of text where the Mac put it; the gateway (web_macos.m)
 * sends that to the old browser. A click or a filled form comes back as a post, is replayed in the Mac's page, and the
 * page is written again. The old browser gets real text, links and form controls - never a picture of the page.
 *
 * One live page per address the guest has open, at most PAGES of them, closed after IDLE seconds unused. Everything of
 * WebKit runs on the main thread; the gateway's threads wait for it. Original code; the idea of a proxy that makes the
 * web usable for old browsers is WebOne's, the method (the page laid out by a current engine) is not. */
#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#import <Network/Network.h>
#include "web.h"
#include "antikythera/qt_movie.h"
#import "antikythera/qt_movie_macos.h"
#import "antikythera/egress.h"
#import "antikythera/font-html.h"
#include "platform.h"
#include <stdlib.h>
#include <string.h>
#include "antikythera_scripts.inc" /* mirror_js[], client_js[]: src/antikythera/ as bytes (tools/build-optics.sh) */

enum { PAGES = 6, IDLE = 900, LOAD_SECONDS = 40 };
@interface PtWebPage : NSObject <WKNavigationDelegate, WKUIDelegate>
@property(nonatomic) WKWebView *view;
@property(nonatomic) NSWindow *window;
@property(nonatomic) NSString *sid, *asked; /* asked: the address the old browser first named for it */
@property(nonatomic) unsigned gen, sx, sy, width;
@property(nonatomic,copy) NSString *token, *owner, *snapshotURL;
@property(nonatomic) BOOL acting;
@property(nonatomic) NSTimeInterval used;
@property(nonatomic) BOOL loading, failed;
@property(nonatomic) NSMutableDictionary<NSString *, NSData *> *rasters; /* "gen/node" -> PNG */
@property(nonatomic, copy) void (^loaded)(void);
@property(nonatomic, copy) NSDictionary<NSNumber *, id> *movies; /* immutable bytes or a rejection reason, for gen */
@end
static NSMutableArray<PtWebPage *> *pages; /* main thread only */

static WKContentWorld *world(void) {
    return [WKContentWorld worldWithName:@"antikythera"]; /* the site's scripts do not see ours */
}
static NSString *plain(NSURL *u) { /* the address as the old browser has it: http://, no fragment */
    NSURLComponents *c = [NSURLComponents componentsWithURL:u resolvingAgainstBaseURL:NO];
    c.host=c.host.lowercaseString;
    if (([c.scheme isEqualToString:@"http"] && c.port.intValue==80) || ([c.scheme isEqualToString:@"https"] && c.port.intValue==443)) c.port=nil;
    if ([c.scheme isEqualToString:@"https"]) c.scheme=@"http";
    c.fragment = nil;
    return c.string ?: @"";
}
static BOOL same(NSString *a, NSString *b) {
    return a && b && [a isEqualToString:b]; /* Paths and queries are case-sensitive. */
}

@implementation PtWebPage
/* A WebKit view for one page, in a window of its own (invisible unless PT_ANTIKYTHERA_SHOW=1): the private egress proxy
 * (none: no page), a non-persistent data store shared by this engine's pages, the mirror script in its own content
 * world. */
- (instancetype)init {
    if ((self = [super init])) {
        WKWebViewConfiguration *c = [WKWebViewConfiguration new];
        nw_proxy_config_t proxy=pt_web_egress();
        if (!proxy) return nil;
        static WKWebsiteDataStore *store; /* Private to this engine, shared by its guest's page navigations. */
        if (!store) {
            store=[WKWebsiteDataStore nonPersistentDataStore];
            store.proxyConfigurations=@[proxy];
        }
        c.websiteDataStore=store;
        c.preferences.javaScriptCanOpenWindowsAutomatically=NO;
        c.allowsAirPlayForMediaPlayback=NO;
        NSString *source = [[NSString alloc] initWithBytes:mirror_js length:mirror_js_len encoding:NSUTF8StringEncoding];
        [c.userContentController addUserScript:[[WKUserScript alloc] initWithSource:source
                                                                      injectionTime:WKUserScriptInjectionTimeAtDocumentEnd
                                                                   forMainFrameOnly:YES
                                                                     inContentWorld:world()]];
        NSRect frame = NSMakeRect(0, 0, (_width=1000), 800);
        _view = [[WKWebView alloc] initWithFrame:frame configuration:c];
        _view.navigationDelegate = self;
        _view.UIDelegate = self;
        /* A window, so that WebKit lays out and runs timers as for a page somebody looks at; behind everything and
         * transparent to the mouse unless PT_ANTIKYTHERA_SHOW=1 (to watch what the Mac's page does). */
        BOOL show = pt_env_flag("PT_ANTIKYTHERA_SHOW");
        _window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:show ? NSWindowStyleMaskTitled | NSWindowStyleMaskResizable : NSWindowStyleMaskBorderless
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
        _window.releasedWhenClosed = NO;
        _window.contentView = _view;
        if (show)
            [_window orderFront:nil];
        else {
            _window.ignoresMouseEvents = YES;
            _window.alphaValue = 0;
            [_window orderBack:nil];
        }
        _sid = [NSString stringWithFormat:@"%08x%08x", arc4random(), arc4random()];
        _rasters = [NSMutableDictionary dictionary];
        _used = NSDate.timeIntervalSinceReferenceDate;
    }
    return self;
}
- (void)webView:(WKWebView *)view runOpenPanelWithParameters:(WKOpenPanelParameters *)params initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(NSArray<NSURL *> *))done {
    (void)view; (void)params; (void)frame; done(nil);
}
- (void)webView:(WKWebView *)view requestMediaCapturePermissionForOrigin:(WKSecurityOrigin *)origin initiatedByFrame:(WKFrameInfo *)frame type:(WKMediaCaptureType)type decisionHandler:(void (^)(WKPermissionDecision))done {
    (void)view; (void)origin; (void)frame; (void)type; done(WKPermissionDecisionDeny);
}
- (void)webView:(WKWebView *)view didReceiveAuthenticationChallenge:(NSURLAuthenticationChallenge *)challenge completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))reply {
    (void)view;
    BOOL tls=[challenge.protectionSpace.authenticationMethod isEqual:NSURLAuthenticationMethodServerTrust];
    reply(tls ? NSURLSessionAuthChallengePerformDefaultHandling : NSURLSessionAuthChallengeCancelAuthenticationChallenge,nil);
}
/* The page is let go: its navigation stops, waiters are released, its window closes. */
- (void)close {
    _owner=nil; _token=nil; _failed=YES;
    [self done];
    _view.navigationDelegate = nil;
    _view.UIDelegate = nil;
    [_view stopLoading];
    [_window close];
}
/* Loading has ended: whoever waits (whenReady) goes on. */
- (void)done {
    _loading = NO;
    void (^then)(void) = _loaded;
    _loaded = nil;
    if (then)
        then();
}
/* A new navigation: what was made of the last document (token, rasters) is dropped. */
- (void)webView:(WKWebView *)v didStartProvisionalNavigation:(WKNavigation *)n {
    (void)v;
    (void)n;
    _token=nil;
    _owner=nil;
    [_rasters removeAllObjects];
    _loading = YES;
    _failed = NO;
}
- (void)webView:(WKWebView *)v didFinishNavigation:(WKNavigation *)n {
    (void)v;
    (void)n;
    [self done];
}
- (void)webView:(WKWebView *)v didFailNavigation:(WKNavigation *)n withError:(NSError *)e {
    (void)v;
    (void)n;
    (void)e;
    _failed=YES;
    [self done];
}
- (void)webView:(WKWebView *)v didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e {
    (void)v;
    (void)n;
    (void)e;
    _failed=YES;
    [self done];
}
/* The Mac's page goes only where the gateway would let the guest go: the web, and never the Mac itself. */
- (void)webView:(WKWebView *)v decidePolicyForNavigationAction:(WKNavigationAction *)a decisionHandler:(void (^)(WKNavigationActionPolicy))h {
    (void)v;
    NSURL *u = a.request.URL;
    NSString *s = u.scheme.lowercaseString;
    BOOL ok = ([s isEqualToString:@"http"] || [s isEqualToString:@"https"]) && pt_web_destination_name([u.host stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"[]"]].UTF8String) &&
              !u.user && !u.password && (!u.port || u.port.intValue==([s isEqual:@"https"] ? 443 : 80));
    h(ok ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
/* Guest pages cannot open another Mac window. */
- (WKWebView *)webView:(WKWebView *)v
        createWebViewWithConfiguration:(WKWebViewConfiguration *)c
                   forNavigationAction:(WKNavigationAction *)a
                        windowFeatures:(WKWindowFeatures *)f {
    (void)c;
    (void)f;
    (void)v;
    (void)a;
    return nil;
}
/* alert(), confirm() and prompt() have nobody to answer them here: dismissed, declined, declined. */
- (void)webView:(WKWebView *)v runJavaScriptAlertPanelWithMessage:(NSString *)m initiatedByFrame:(WKFrameInfo *)f completionHandler:(void (^)(void))h {
    (void)v;
    (void)m;
    (void)f;
    h();
}
- (void)webView:(WKWebView *)v runJavaScriptConfirmPanelWithMessage:(NSString *)m initiatedByFrame:(WKFrameInfo *)f completionHandler:(void (^)(BOOL))h {
    (void)v;
    (void)m;
    (void)f;
    h(NO);
}
- (void)webView:(WKWebView *)v
        runJavaScriptTextInputPanelWithPrompt:(NSString *)p
                                  defaultText:(NSString *)d
                             initiatedByFrame:(WKFrameInfo *)f
                            completionHandler:(void (^)(NSString *))h {
    (void)v;
    (void)p;
    (void)d;
    (void)f;
    h(nil);
}
/* When the page is no longer loading (or after LOAD_SECONDS), and its own scripts have gone quiet: then(). Main thread. */
- (void)whenReady:(void (^)(void))then {
    __weak PtWebPage *me = self;
    void (^quiet)(void) = ^{
        [me.view callAsyncJavaScript:@"return await __antikythera.settled(400, 6000)"
                           arguments:nil
                             inFrame:nil
                      inContentWorld:world()
                   completionHandler:^(id r, NSError *e) {
                       (void)r;
                       (void)e; /* a page without our script (a failed load): written as it is, empty */
                       then();
                   }];
    };
    if (!_loading) {
        quiet();
        return;
    }
    if (_loaded) { then(); return; } /* Caller checks loading before snapshotting. */
    _loaded = quiet;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)LOAD_SECONDS * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (me.loaded == quiet) /* still this wait: a page that never finishes loading is written as far as it got */
            [me done];
    });
}
@end

/* The live page of session sid, still on the site (authority) the old browser knows it by, loaded and not failed; nil
 * otherwise. */
static PtWebPage *by_sid(NSString *sid, NSString *authority) {
    for (PtWebPage *p in pages)
        if ([p.sid isEqualToString:sid] && [p.owner isEqualToString:authority] && [p.view.URL.host.lowercaseString isEqual:authority] && p.token && !p.loading && !p.failed && NSDate.timeIntervalSinceReferenceDate-p.used<=IDLE)
            return p;
    return nil;
}
static PtWebPage *page_for(NSURL *url) { /* the live page at this address, or a new one loading it; main thread */
    if (!pages)
        pages = [NSMutableArray array];
    NSTimeInterval now = NSDate.timeIntervalSinceReferenceDate;
    NSString *want = plain(url);
    PtWebPage *found = nil;
    for (PtWebPage *p in [pages copy]) {
        if (now - p.used > IDLE) {
            [p close];
            [pages removeObject:p];
        } else if (!found && (p.view.URL ? same(plain(p.view.URL), want) : same(p.asked, want)))
            found = p;
    }
    if (!found) {
        while (pages.count >= PAGES) { /* the one unused longest makes room */
            PtWebPage *old = pages[0];
            for (PtWebPage *p in pages)
                if (p.used < old.used)
                    old = p;
            [old close];
            [pages removeObject:old];
        }
        found = [PtWebPage new];
        if (!found) return nil;
        found.asked = want;
        [pages addObject:found];
        found.loading = YES;
        [found.view loadRequest:[NSURLRequest requestWithURL:url]];
    }
    found.used = now;
    return found;
}
/* Waits for the semaphore for at most `seconds`; NO on time-out. */
static BOOL wait_for(dispatch_semaphore_t s, int seconds) {
    return !dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, (int64_t)seconds * NSEC_PER_SEC));
}

/* PT_ANTIKYTHERA=1: pages are rendered on the Mac for the guest's browsers (read once). */
int pt_web_render_on(void) {
    static int on;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ on=pt_env_flag("PT_ANTIKYTHERA"); });
    return on;
}
const uint8_t *pt_web_client(size_t *n) {
    *n = client_js_len;
    return client_js;
}
/* The page at url, written for the old browser. 0 and *html (malloc'd, *n bytes); 1 and *moved (malloc'd) when the
 * page lives at another address than the one asked for (a redirect: the old browser should go there); -1 on failure. */
int pt_web_page(const char *url, int profile, uint8_t **html, size_t *n, char **moved) {
    NSURL *u = [NSURL URLWithString:@(url)];
    *html = NULL;
    *moved = NULL;
    if (!u || NSThread.isMainThread)
        return -1;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block NSData *out = nil;
    __block NSString *elsewhere = nil;
    __block NSArray *mediaItems=nil;
    __block PtWebPage *rendered=nil;
    __block unsigned mediaGeneration=0;
    dispatch_async(dispatch_get_main_queue(), ^{
        PtWebPage *p = page_for(u);
        if (!p) { dispatch_semaphore_signal(done); return; }
        [p whenReady:^{
            if (p.loading || p.failed || !p.view.URL || ![p.view.URL.host length]) { dispatch_semaphore_signal(done); return; }
            if (p.view.URL && !same(plain(p.view.URL), plain(u))) {
                elsewhere = plain(p.view.URL);
                dispatch_semaphore_signal(done);
                return;
            }
            unsigned gen=++p.gen;
            p.movies=nil;
            p.token=[NSUUID.UUID.UUIDString stringByReplacingOccurrencesOfString:@"-" withString:@""];
            p.owner=p.view.URL.host.lowercaseString;
            p.snapshotURL=plain(p.view.URL);
            NSDictionary *o = @{@"sid" : p.sid, @"auth" : p.token, @"gen" : @(gen), @"profile" : @(profile), @"sx" : @(p.sx), @"sy" : @(p.sy)};
            p.sx = p.sy = 0;
            [p.view callAsyncJavaScript:@"var s = __antikythera.snapshot(o); s.png = await __antikythera.rasters(s.svg); return s;"
                              arguments:@{@"o" : o}
                                inFrame:nil
                         inContentWorld:world()
                      completionHandler:^(id r, NSError *e) {
                          if (p.gen==gen && p.token && [r isKindOfClass:NSDictionary.class] && [r[@"html"] isKindOfClass:NSString.class] && [r[@"html"] lengthOfBytesUsingEncoding:NSUTF8StringEncoding] <= 8u*1024*1024) {
                              [p.rasters removeAllObjects];
                              size_t imageBytes=0; unsigned imageCount=0;
                              for (NSDictionary *d in [r[@"png"] isKindOfClass:NSArray.class] ? r[@"png"] : @[]) {
                                  NSString *s = [d isKindOfClass:NSDictionary.class] ? d[@"png"] : nil;
                                  NSRange comma = [s isKindOfClass:NSString.class] ? [s rangeOfString:@","] : NSMakeRange(NSNotFound, 0);
                                  if (s.length>4u*1024*1024 || ++imageCount>256 || imageBytes+s.length>16u*1024*1024) continue;
                                  imageBytes+=s.length;
                                  NSData *png = comma.location == NSNotFound ? nil : [[NSData alloc] initWithBase64EncodedString:[s substringFromIndex:comma.location + 1] options:0];
                                  if (png)
                                      p.rasters[[NSString stringWithFormat:@"%u/%@", p.gen, d[@"id"]]] = png;
                              }
                              mediaItems = [r[@"movies"] isKindOfClass:NSArray.class] ? r[@"movies"] : nil;
                              rendered = p;
                              mediaGeneration = gen;
                              out = [pt_web_font_html(r[@"html"], r[@"fonts"]) dataUsingEncoding:NSUTF8StringEncoding];
                          } else if (e)
                              NSLog(@"web: %@ could not be written for the old browser: %@", u.absoluteString, e.localizedDescription);
                          dispatch_semaphore_signal(done);
                      }];
        }];
    });
    if (!wait_for(done, LOAD_SECONDS + 20))
        return -1;
    if (elsewhere) {
        *moved = strdup(elsewhere.UTF8String);
        return *moved ? 1 : -1;
    }
    if (out.length && mediaItems.count) {
        NSDictionary *files=pt_qt_capture_movies(mediaItems); /* gateway thread */
        __block BOOL current=NO;
        dispatch_sync(dispatch_get_main_queue(), ^{
            current=rendered && rendered.gen==mediaGeneration && by_sid(rendered.sid,rendered.owner)==rendered;
            if (current) rendered.movies=files;
        });
        if (!current) return -1;
    }
    if (!out.length || !(*html = malloc(out.length)))
        return -1;
    memcpy(*html, out.bytes, *n = out.length);
    return 0;
}
/* What the user did in the old page (json: pt_web_post_json), replayed in the Mac's page sid. 0 and *location (malloc'd):
 * where the old browser goes for the page as it is now; -1 when that page is gone. */
int pt_web_post(const char *sid, const char *authority, const char *json, char **location) {
    *location = NULL;
    id post = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:json length:strlen(json)] options:0 error:NULL];
    NSString *s = @(sid);
    if (![post isKindOfClass:NSDictionary.class] || NSThread.isMainThread)
        return -1;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block NSString *at = nil;
    dispatch_async(dispatch_get_main_queue(), ^{
        PtWebPage *p = by_sid(s,@(authority));
        if (!p || ![p.token isEqual:post[@"auth"]] || p.gen != [post[@"g"] unsignedIntValue] || p.acting) {
            dispatch_semaphore_signal(done);
            return;
        }
        p.used = NSDate.timeIntervalSinceReferenceDate;
        unsigned w=[post[@"width"] unsignedIntValue];
        if (w>=240 && w<=8192) {
            p.width=w; [p.window setContentSize:NSMakeSize(w,800)];
            at=plain(p.view.URL); p.token=nil;
            dispatch_semaphore_signal(done); return;
        }
        p.acting=YES;
        p.token=nil; /* One form submission, even if the browser retries. */
        p.sx = [post[@"sx"] unsignedIntValue];
        p.sy = [post[@"sy"] unsignedIntValue];
        [p.view callAsyncJavaScript:@"__antikythera.act(post); return await __antikythera.settled(300, 5000)"
                          arguments:@{@"post" : post}
                            inFrame:nil
                     inContentWorld:world()
                  completionHandler:^(id r, NSError *e) {
                      (void)r;
                      (void)e; /* a click that left the page ends our script with an error: the new page is the answer */
                      /* a navigation the click began is announced a moment later: wait for it before asking */
                      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 4), dispatch_get_main_queue(), ^{
                          [p whenReady:^{
                              p.acting=NO;
                              at = p.view.URL ? plain(p.view.URL) : nil;
                              dispatch_semaphore_signal(done);
                          }];
                      });
                  }];
    });
    if (!wait_for(done, LOAD_SECONDS + 20) || !at)
        return -1;
    return (*location = strdup(at.UTF8String)) ? 0 : -1;
}
/* A drawing of snapshot gen of page sid as PNG (malloc'd); -1 when there is none. */
int pt_web_raster(const char *sid, const char *authority, unsigned gen, unsigned node, uint8_t **png, size_t *n) {
    NSString *s = @(sid), *key = [NSString stringWithFormat:@"%u/%u", gen, node];
    __block NSData *d = nil;
    *png = NULL;
    if (NSThread.isMainThread)
        return -1;
    dispatch_sync(dispatch_get_main_queue(), ^{
        PtWebPage *p = by_sid(s,@(authority));
        if (p.gen == gen) d = p.rasters[key];
    });
    if (!d.length || !(*png = malloc(d.length)))
        return -1;
    memcpy(*png, d.bytes, *n = d.length);
    return 0;
}

/* Passive polls collect updates. Authenticated actions may also trigger a navigation. */
int pt_web_poll(const char *sid,const char *authority,const char *json,uint8_t **xml,size_t *length) {
    *xml=NULL; *length=0;
    if (NSThread.isMainThread) return -1;
    NSDictionary *post=[NSJSONSerialization JSONObjectWithData:[@(json) dataUsingEncoding:NSUTF8StringEncoding] options:0 error:NULL];
    if (![post isKindOfClass:NSDictionary.class]) return -1;
    NSString *session=@(sid), *origin=@(authority);
    dispatch_semaphore_t done=dispatch_semaphore_create(0);
    __block NSData *packet=nil;
    dispatch_async(dispatch_get_main_queue(),^{
        PtWebPage *p=by_sid(session,origin);
        if (!p || p.acting || p.gen!=[post[@"g"] unsignedIntValue] || ![p.token isEqual:post[@"auth"]]) {
            dispatch_semaphore_signal(done); return;
        }
        p.used=NSDate.timeIntervalSinceReferenceDate;
        NSString *address=p.snapshotURL;
        [p.view callAsyncJavaScript:@"return await __antikythera.liveUpdate(post)" arguments:@{@"post":post} inFrame:nil inContentWorld:world()
                completionHandler:^(id data,NSError *error) {
            void (^finish)(void)=^{
                NSURL *url=p.view.URL;
                if (url && !p.failed && !url.user && !url.password && url.host.length &&
                    ([url.scheme isEqual:@"https"] || [url.scheme isEqual:@"http"]) && ![plain(url) isEqual:address]) {
                    NSString *next=[plain(url) stringByReplacingOccurrencesOfString:@"&" withString:@"&amp;"];
                    next=[next stringByReplacingOccurrencesOfString:@"<" withString:@"&lt;"];
                    packet=[[NSString stringWithFormat:@"<navigate>%@</navigate>",next] dataUsingEncoding:NSUTF8StringEncoding];
                } else if (!error && [p.token isEqual:post[@"auth"]] && [data isKindOfClass:NSString.class] && [data lengthOfBytesUsingEncoding:NSUTF8StringEncoding]<=4u*1024*1024)
                    packet=[data dataUsingEncoding:NSUTF8StringEncoding];
                dispatch_semaphore_signal(done);
            };
            if ([post[@"op"] intValue]==1)
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC/8),dispatch_get_main_queue(),finish);
            else finish();
        }];
    });
    if (!wait_for(done,10) || !packet) return -1;
    if (packet.length) {
        *xml=malloc(packet.length);
        if (!*xml) return -1;
        memcpy(*xml,packet.bytes,packet.length); *length=packet.length;
    }
    return 0;
}

/* Called by the gateway worker. The returned object retains the immutable movie while the socket drains. */
id pt_web_movie(NSString *sid, NSString *authority, unsigned gen, unsigned node) {
    if (NSThread.isMainThread) return nil;
    __block id file=nil;
    dispatch_sync(dispatch_get_main_queue(), ^{
        PtWebPage *p=by_sid(sid,authority);
        if (p && p.gen==gen) file=p.movies[@(node)];
    });
    return file;
}
