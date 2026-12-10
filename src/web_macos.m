/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Web gateway, so that even Safari 2.0 shows something of today's sites. The guest's plain-HTTP connections (port 80,
 * diverted by net_user.c) end here. The Mac fetches the same address over HTTPS (plain HTTP when the site has none), https://
 * in pages, styles and scripts becomes http:// so the next click comes back here, HSTS and CSP are dropped, cookies lose
 * Secure, and WebP/AVIF/HEIC images become JPEG or PNG. Port 443 stays plain NAT: PowerFox and other current guest browsers
 * do their own TLS. Original code, inspired by the WebOne proxy. Hosts on the Mac's loopback are refused, as in the NAT.
 * Rewritten bodies are held whole in memory; other bodies stream. */
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <Network/Network.h>
#import <Network/NSURLSession+Network.h>
#include "web.h"
#include "antikythera/qt_movie.h"
#import "antikythera/qt_movie_macos.h"
#import "antikythera/egress.h"
#include "antikythera/charset.h"
#include "platform.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
static BOOL send_all(int fd, const void *p, size_t n) {
    const uint8_t *b = p;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return NO;
        b += w;
        n -= (size_t)w;
    }
    return YES;
}
static NSString *html(NSString *s) {
    return [[[s stringByReplacingOccurrencesOfString:@"&" withString:@"&amp;"]
            stringByReplacingOccurrencesOfString:@"<"
                                      withString:@"&lt;"] stringByReplacingOccurrencesOfString:@">" withString:@"&gt;"];
}
/* Sends a small HTML error page with the status code. */
static void answer(int fd, int code, NSString *text) {
    NSData *body = [[NSString
            stringWithFormat:
                    @"<html><head><title>Ptolemy</title></head><body><h3>Ptolemy web gateway</h3><p>%@</p></body></html>\n",
                    html(text)] dataUsingEncoding:NSUTF8StringEncoding];
    NSString *head = [NSString
            stringWithFormat:
                    @"HTTP/1.0 %d %@\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                    code,
                    code == 400   ? @"Bad Request"
                    : code == 405 ? @"Method Not Allowed"
                    : code == 415 ? @"Unsupported Media Type"
                    : code == 411 ? @"Length Required"
                    : code == 413 ? @"Payload Too Large"
                    : code == 403 ? @"Forbidden"
                                  : @"Bad Gateway",
                    (unsigned long)body.length];
    NSData *h = [head dataUsingEncoding:NSUTF8StringEncoding];
    if (send_all(fd, h.bytes, h.length))
        send_all(fd, body.bytes, body.length);
}
static NSString *downgraded(NSString *s) {
    return [s stringByReplacingOccurrencesOfString:@"https://" withString:@"http://"];
}
/* The host names the Mac itself (loopback, any address): not reachable from the guest, as net_user.c refuses 127/8. */
int pt_web_local_host(const char *host) {
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *list = NULL;
    if (getaddrinfo(host, NULL, &hints, &list))
        return NO;
    BOOL local = NO;
    for (struct addrinfo *a = list; a; a = a->ai_next) {
        if (a->ai_family == AF_INET) {
            uint32_t v = ntohl(((struct sockaddr_in *)a->ai_addr)->sin_addr.s_addr);
            local |= v >> 24 == 127 || v >> 24 == 0;
        } else if (a->ai_family == AF_INET6) {
            const struct in6_addr *v = &((struct sockaddr_in6 *)a->ai_addr)->sin6_addr;
            local |= IN6_IS_ADDR_LOOPBACK(v) || IN6_IS_ADDR_UNSPECIFIED(v) ||
                     (IN6_IS_ADDR_V4MAPPED(v) && (v->s6_addr[12] == 127 || !v->s6_addr[12]));
        }
    }
    freeaddrinfo(list);
    return local;
}
/* WebP/AVIF/HEIC, which no guest's browser decodes: PNG when the image has alpha, else JPEG. */
static NSData *transcode(NSData *d, NSString **type) {
    CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)d, NULL);
    if (!src)
        return nil;
    CGImageRef image = CGImageSourceCreateImageAtIndex(src, 0, NULL);
    CFRelease(src);
    if (!image)
        return nil;
    CGImageAlphaInfo a = CGImageGetAlphaInfo(image);
    BOOL alpha = !(a == kCGImageAlphaNone || a == kCGImageAlphaNoneSkipLast || a == kCGImageAlphaNoneSkipFirst);
    NSMutableData *out = [NSMutableData data];
    CGImageDestinationRef dst = CGImageDestinationCreateWithData(
            (__bridge CFMutableDataRef)out, alpha ? CFSTR("public.png") : CFSTR("public.jpeg"), 1, NULL);
    if (dst) {
        NSDictionary *o = alpha ? @{} : @{(__bridge id)kCGImageDestinationLossyCompressionQuality : @0.85};
        CGImageDestinationAddImage(dst, image, (__bridge CFDictionaryRef)o);
        if (!CGImageDestinationFinalize(dst))
            out = nil;
        CFRelease(dst);
    } else
        out = nil;
    CGImageRelease(image);
    *type = alpha ? @"image/png" : @"image/jpeg";
    return out;
}
/* An answer of the gateway's own (Antikythera): a body, or with location a redirect there. */
static void reply(int fd, int code, NSString *type, const void *body, size_t n, NSString *location) {
    NSMutableString *h = [NSMutableString stringWithFormat:@"HTTP/1.0 %d %@\r\n", code, code == 200 ? @"OK" : code == 302 ? @"Found" : @"Not Found"];
    if (type)
        [h appendFormat:@"Content-Type: %@\r\n", type];
    if (location && [location rangeOfCharacterFromSet:NSCharacterSet.newlineCharacterSet].location == NSNotFound)
        [h appendFormat:@"Location: %@\r\n", location];
    /* a page is the Mac's page at this moment: never from the old browser's cache; the script and the pixel may stay */
    [h appendString:@"Referrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n"];
    [h appendFormat:@"Cache-Control: %@\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                    @"no-store", (unsigned long)n];
    NSData *d = [h dataUsingEncoding:NSUTF8StringEncoding];
    if (send_all(fd, d.bytes, d.length) && n)
        send_all(fd, body, n);
}
enum { WEB_BUFFER_MAX = 64 << 20 }; /* a body rewritten in memory (pages, scripts, catalogs, images to transcode) */
static NSURLSessionConfiguration *configuration(void) {
    static NSURLSessionConfiguration *c;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        c = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        if (pt_web_render_on()) {
            nw_proxy_config_t proxy=pt_web_egress();
            if (!proxy) { c=nil; return; }
            c.proxyConfigurations=@[proxy];
            c.URLCredentialStorage=nil;
        }
        c.HTTPCookieStorage = nil;
        c.HTTPShouldSetCookies = NO;
        c.URLCache = nil;
        c.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        c.timeoutIntervalForRequest = 600;
    }); /* the guest drains slowly (writes block the delegate) */
    return c;
}
@interface PtWebLink : NSObject <NSURLSessionDataDelegate>
- (instancetype)initWithSocket:(int)fd;
- (void)run;
@end
@implementation PtWebLink {
    int _fd;
    BOOL _plain, _buffer, _head, _short;
    NSMutableURLRequest *_request;
    NSMutableData *_body;
    NSHTTPURLResponse *_response;
    NSError *_error;
    dispatch_semaphore_t _done;
    long long _sent;
    int _profile; /* the guest browser (pt_web_profile) */
    BOOL _page, _render; /* Antikythera: the request may be a page; the site answered with one, the Mac renders it */
}
- (instancetype)initWithSocket:(int)fd {
    if ((self = [super init])) {
        _fd = fd;
        _body = [NSMutableData data];
        _done = dispatch_semaphore_create(0);
    }
    return self;
}
- (BOOL)sendHead:(long long)length type:(NSString *)type {
    NSInteger code = _response.statusCode == 308 ? 301 : _response.statusCode; /* 308 is newer than Tiger */
    NSMutableString *h =
            [NSMutableString stringWithFormat:@"HTTP/1.0 %ld %@\r\n", (long)code, code < 400 ? @"OK" : @"Error"];
    static NSSet *drop;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        drop = [NSSet setWithArray:@[
            @"content-encoding", @"content-length", @"transfer-encoding", @"connection", @"keep-alive",
            @"strict-transport-security", @"content-security-policy", @"content-security-policy-report-only",
            @"alt-svc", @"set-cookie", @"public-key-pins", @"expect-ct", @"upgrade"
        ]];
    });
    [_response.allHeaderFields enumerateKeysAndObjectsUsingBlock:^(NSString *k, NSString *v, BOOL *stop) {
        (void)stop;
        NSString *l = k.lowercaseString;
        if ([drop containsObject:l] ||
            [v rangeOfCharacterFromSet:NSCharacterSet.newlineCharacterSet].location != NSNotFound)
            return;
        if (type && [l isEqualToString:@"content-type"])
            v = type;
        if ([l isEqualToString:@"location"] || [l isEqualToString:@"content-location"] ||
            [l isEqualToString:@"refresh"] || [l isEqualToString:@"link"])
            v = downgraded(v);
        [h appendFormat:@"%@: %@\r\n", k, v];
    }];
    NSDateFormatter *f = [NSDateFormatter new];
    f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    f.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"GMT"];
    f.dateFormat = @"EEE, dd MMM yyyy HH:mm:ss 'GMT'";
    for (NSHTTPCookie *c in
         [NSHTTPCookie cookiesWithResponseHeaderFields:_response.allHeaderFields
                                                forURL:_response.URL]) { /* one per line, without Secure/SameSite */
        [h appendFormat:@"Set-Cookie: %@=%@; path=%@", c.name, c.value, c.path.length ? c.path : @"/"];
        if ([c.domain hasPrefix:@"."])
            [h appendFormat:@"; domain=%@", c.domain];
        if (c.expiresDate)
            [h appendFormat:@"; expires=%@", [f stringFromDate:c.expiresDate]];
        if (c.HTTPOnly)
            [h appendString:@"; HttpOnly"];
        [h appendString:@"\r\n"];
    }
    if (length >= 0)
        [h appendFormat:@"Content-Length: %lld\r\n", length];
    [h appendString:@"Connection: close\r\n\r\n"];
    NSData *d = [h dataUsingEncoding:NSUTF8StringEncoding];
    return send_all(_fd, d.bytes, d.length);
}
- (void)URLSession:(NSURLSession *)s
                              task:(NSURLSessionTask *)t
        willPerformHTTPRedirection:(NSHTTPURLResponse *)r
                        newRequest:(NSURLRequest *)q
                 completionHandler:(void (^)(NSURLRequest *))handler {
    (void)s;
    (void)t;
    (void)r;
    (void)q;
    handler(nil);
} /* Tiger follows them itself (Location downgraded) */
- (void)URLSession:(NSURLSession *)s
                  dataTask:(NSURLSessionDataTask *)t
        didReceiveResponse:(NSURLResponse *)r
         completionHandler:(void (^)(NSURLSessionResponseDisposition))handler {
    (void)s;
    (void)t;
    _response = (NSHTTPURLResponse *)r;
    NSString *type = _response.MIMEType.lowercaseString ?: @"";
    if (_page && _response.statusCode == 200 && [type isEqualToString:@"text/html"]) {
        _render = YES; /* the Mac's WebKit loads it itself (antikythera_macos.m); this fetch only found out what it is */
        handler(NSURLSessionResponseCancel);
        return;
    }
    /* Software Update's catalog is application/x-apple-plist and keeps https:// for every .dist: rewritten too, by type or name. */
    NSString *ext = _request.URL.pathExtension.lowercaseString ?: @"";
    _buffer = !_head &&
              ([type hasPrefix:@"text/"] || [type containsString:@"javascript"] || [type containsString:@"json"] ||
               [type containsString:@"xml"] || [type containsString:@"plist"] ||
               [@[ @"sucatalog", @"dist", @"smd", @"plist" ] containsObject:ext] ||
               [@[ @"image/webp", @"image/avif", @"image/heic", @"image/heif" ] containsObject:type]);
    /* A body passed through unchanged keeps the site's length, unless the Mac decoded it (Content-Encoding); without it
     * Software Update's download of a 79 MB package failed (NSURLErrorDomain -1005, size "------"). */
    NSString *coding = [_response valueForHTTPHeaderField:@"Content-Encoding"];
    long long length = !coding.length || [coding caseInsensitiveCompare:@"identity"] == NSOrderedSame
                               ? _response.expectedContentLength
                               : -1;
    handler(_buffer || [self sendHead:length type:nil] ? NSURLSessionResponseAllow : NSURLSessionResponseCancel);
}
- (void)URLSession:(NSURLSession *)s dataTask:(NSURLSessionDataTask *)t didReceiveData:(NSData *)d {
    (void)s;
    if (_buffer && _body.length + d.length <= WEB_BUFFER_MAX) {
        [_body appendData:d];
        return;
    }
    if (_buffer) { /* too large to rewrite in memory: what came so far and the rest go through as they are */
        _buffer = NO;
        if (![self sendHead:-1 type:nil] || !send_all(_fd, _body.bytes, _body.length)) {
            _short = YES;
            [t cancel];
            return;
        }
        _sent = (long long)_body.length;
        _body = [NSMutableData data];
    }
    __block BOOL ok = YES;
    [d enumerateByteRangesUsingBlock:^(const void *p, NSRange r, BOOL *stop) {
        if (!(ok = send_all(self->_fd, p, r.length)))
            *stop = YES;
    }];
    if (ok)
        _sent += (long long)d.length;
    else {
        _short = YES;
        [t cancel];
    }
}
- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)t didCompleteWithError:(NSError *)e {
    (void)t;
    if (e && !_response &&
        !_plain) { /* no HTTPS there (or it failed before any answer): the site as asked, over plain HTTP */
        _plain = YES;
        NSURLComponents *u = [NSURLComponents componentsWithURL:_request.URL resolvingAgainstBaseURL:NO];
        u.scheme = @"http";
        _request.URL = u.URL;
        [[s dataTaskWithRequest:_request] resume];
        return;
    }
    _error = e;
    dispatch_semaphore_signal(_done);
}
/* The gateway's own addresses (web.h, /_pt/...). rest: what of the request's body came with its head. */
- (void)own:(const PtWebRoute *)route request:(const PtWebRequest *)q rest:(const char *)rest length:(size_t)have {
    static const uint8_t pixel[] = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0x21, 0xf9, 4,
                                    1, 0, 0, 0, 0, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 1, 0x44, 0, 0x3b}; /* 1x1, transparent */
    uint8_t *bytes = NULL;
    size_t n = 0;
    char *where = NULL;
    NSString *authority=nil;
    const char *host=pt_web_header(q,"Host");
    if (host) {
        NSString *h=[@(host) lowercaseString];
        if ([h hasSuffix:@":80"]) h=[h substringToIndex:h.length-3];
        NSURL *root=[NSURL URLWithString:[@"http://" stringByAppendingString:h]];
        if (root.host && [root.host.lowercaseString isEqual:h] && !root.user && !root.password)
            authority=h;
    }
    if (!authority || (q->target[0]!='/' && ![[NSURL URLWithString:@(q->target)].host.lowercaseString isEqual:authority])) {
        answer(_fd,403,@"Invalid page origin."); return;
    }
    switch (route->kind) {
    case PT_WEB_CLIENT: {
        const uint8_t *script = pt_web_client(&n);
        reply(_fd, 200, @"text/javascript", script, n, nil);
        break;
    }
    case PT_WEB_GIF:
        reply(_fd, 200, @"image/gif", pixel, sizeof pixel, nil);
        break;
    case PT_WEB_WIDTH:
        answer(_fd,403,@"Use the current page form to change its width.");
        break;
    case PT_WEB_RASTER:
        if (!pt_web_raster(route->sid, authority.UTF8String, route->gen, route->node, &bytes, &n))
            reply(_fd, 200, @"image/png", bytes, n, nil);
        else
            reply(_fd, 404, nil, NULL, 0, nil);
        break;
    case PT_WEB_LIVE:
    case PT_WEB_POST: {
        size_t want=0;
        if (!pt_web_form_length(q,&want)) { answer(_fd,400,@"Invalid form."); break; }
        for (NSString *name in @[@"Origin",@"Referer"]) {
            const char *field=pt_web_header(q,name.UTF8String);
            if (!field) continue; /* some classic clients omit both; the body token is mandatory */
            NSURL *origin=[NSURL URLWithString:@(field)];
            if (![origin.scheme.lowercaseString isEqual:@"http"] || ![origin.host.lowercaseString isEqual:authority] ||
                origin.user || origin.password || (origin.port && origin.port.intValue!=80)) {
                answer(_fd,403,@"Invalid form origin."); return;
            }
        }
        NSMutableData *b = [NSMutableData dataWithBytes:rest length:MIN(have, (size_t)want)];
        while (b.length < want) {
            uint8_t chunk[16384];
            ssize_t r = read(_fd, chunk, MIN(sizeof chunk, (size_t)(want - b.length)));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            [b appendBytes:chunk length:(NSUInteger)r];
        }
        char *json = b.length == want ? pt_web_post_json(b.bytes, b.length) : NULL;
        if (json && route->kind==PT_WEB_LIVE && !pt_web_poll(route->sid,authority.UTF8String,json,&bytes,&n)) {
            if ([(@(q->target)) hasSuffix:@"?frame=1"]) {
                NSString *text=n ? [[NSString alloc] initWithBytes:bytes length:n encoding:NSUTF8StringEncoding] : @"";
                text=[text stringByReplacingOccurrencesOfString:@"&" withString:@"&amp;"];
                text=[text stringByReplacingOccurrencesOfString:@"<" withString:@"&lt;"];
                NSData *body=[[NSString stringWithFormat:@"<html><head><meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\"></head><body><textarea id=\"pt-packet\">%@</textarea></body></html>",text] dataUsingEncoding:NSUTF8StringEncoding];
                reply(_fd,200,@"text/html; charset=utf-8",body.bytes,body.length,nil);
            } else reply(_fd,n ? 200 : 204,@"application/xml; charset=utf-8",bytes,n,nil);
        }
        else if (json && route->kind==PT_WEB_POST && !pt_web_post(route->sid,authority.UTF8String,json,&where))
            reply(_fd,302,nil,NULL,0,@(where));
        else
            answer(_fd,403,@"This form has expired. Reload the page.");
        free(json);
        break;
    }
    case PT_WEB_MEDIA: {
        id item=pt_web_movie(@(route->sid),authority,route->gen,route->node);
        NSData *movie=[item isKindOfClass:NSData.class] ? item : nil;
        if (!movie) {
            if ([item isKindOfClass:NSString.class]) answer(_fd,415,item);
            else reply(_fd,404,nil,NULL,0,nil);
            break;
        }
        size_t first=0, count=0;
        BOOL headOnly=!strcmp(q->method,"HEAD");
        int status=pt_qt_range(headOnly ? NULL : pt_web_header(q,"Range"),movie.length,&first,&count);
        NSMutableString *h=[NSMutableString stringWithFormat:@"HTTP/1.0 %d %@\r\n",status,
                         status==200?@"OK":status==206?@"Partial Content":@"Range Not Satisfiable"];
        if (status==206)
            [h appendFormat:@"Content-Range: bytes %zu-%zu/%zu\r\n",first,first+count-1,(size_t)movie.length];
        if (status==416) {
            [h appendFormat:@"Content-Range: bytes */%zu\r\n",(size_t)movie.length];
            count=0;
        }
        [h appendFormat:@"Accept-Ranges: bytes\r\nCache-Control: no-store\r\nContent-Type: video/mp4\r\n"
                         @"Content-Length: %zu\r\nConnection: close\r\n\r\n",count];
        NSData *header=[h dataUsingEncoding:NSASCIIStringEncoding];
        if (send_all(_fd,header.bytes,header.length) && !headOnly && count)
            send_all(_fd,(const uint8_t *)movie.bytes+first,count);
        break;
    }
    default:
        reply(_fd, 404, nil, NULL, 0, nil);
    }
    free(bytes);
    free(where);
}
- (void)run {
    char *head = malloc(PT_WEB_HEAD);
    size_t n = 0, end = 0;
    if (!head)
        return;
    while (!end && n < PT_WEB_HEAD) {
        ssize_t r = read(_fd, head + n, PT_WEB_HEAD - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        n += (size_t)r;
        char *a = memmem(head, n, "\r\n\r\n", 4), *b = memmem(head, n, "\n\n", 2);
        if (a && (!b || a < b))
            end = (size_t)(a - head) + 4;
        else if (b)
            end = (size_t)(b - head) + 2;
    }
    PtWebRequest q;
    if (!end || pt_web_parse(head, end, &q)) {
        if (n)
            answer(_fd, 400, @"This request could not be read.");
        free(head);
        return;
    }
    _profile = pt_web_profile(pt_web_header(&q, "User-Agent"));
    PtWebRoute route = {.kind = PT_WEB_PASS};
    if (pt_web_render_on() && pt_web_route(&q, &route) != PT_WEB_PASS && route.kind != PT_WEB_PAGE) {
        [self own:&route request:&q rest:head + end length:n - end];
        free(head);
        return;
    }
    _page = route.kind == PT_WEB_PAGE;
    NSString *host = nil, *path = nil;
    const char *target = q.target;
    if (!strncasecmp(target, "http://", 7)) {
        const char *p = strchr(target + 7, '/');
        host = p ? [[NSString alloc] initWithBytes:target + 7
                                            length:(NSUInteger)(p - target - 7)
                                          encoding:NSUTF8StringEncoding]
                 : @(target + 7);
        path = p ? @(p) : @"/";
    } else if (target[0] == '/') {
        const char *h = pt_web_header(&q, "Host");
        host = h ? @(h) : nil;
        path = @(target);
    }
    if (!strcmp(q.method, "CONNECT")) {
        answer(_fd, 405,
               @"Secure connections through the gateway are not supported: type http:// instead of https://.");
        free(head);
        return;
    }
    if (!host.length || !path) {
        answer(_fd, 400, @"The request names no web site.");
        free(head);
        return;
    }
    if ([host hasSuffix:@":80"])
        host = [host substringToIndex:host.length - 3];
    NSString *text = [NSString stringWithFormat:@"https://%@%@", host, path];
    NSURL *url = [NSURL URLWithString:text];
    if (!url) {
        NSMutableCharacterSet *ok = [NSCharacterSet.URLQueryAllowedCharacterSet mutableCopy];
        [ok addCharactersInString:@"%#"];
        url = [NSURL URLWithString:[text stringByAddingPercentEncodingWithAllowedCharacters:ok]];
    }
    if (!url.host.length || (pt_web_render_on() && (url.user || url.password || (url.port && url.port.intValue!=443)))) {
        answer(_fd, 400, @"The address could not be read.");
        free(head);
        return;
    }
    const char *destination=[url.host stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"[]"]].UTF8String;
    if (pt_web_render_on() ? !pt_web_destination_name(destination) : pt_web_local_host(destination)) {
        answer(_fd, 403, @"The Mac itself is not reachable from here.");
        free(head);
        return;
    }
    _request = [NSMutableURLRequest requestWithURL:url];
    _request.HTTPMethod = @(q.method);
    _request.HTTPShouldHandleCookies = NO;
    _head = !strcmp(q.method, "HEAD");
    static NSSet *skip;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        skip = [NSSet setWithArray:@[
            @"host", @"connection", @"proxy-connection", @"keep-alive", @"proxy-authorization", @"te", @"trailer",
            @"transfer-encoding", @"upgrade", @"content-length", @"accept-encoding", @"expect"
        ]];
    });
    for (unsigned i = 0; i < q.headers; i++) {
        NSString *k = [[NSString alloc] initWithUTF8String:q.name[i]],
                 *v = [[NSString alloc] initWithUTF8String:q.value[i]]
                              ?: [[NSString alloc] initWithCString:q.value[i] encoding:NSISOLatin1StringEncoding];
        NSString *l = k.lowercaseString;
        if (pt_web_render_on() && ([l isEqualToString:@"referer"] || [l isEqualToString:@"origin"]) &&
            [[NSURL URLWithString:v].path hasPrefix:@"/_pt/"]) continue;
        if (!k || !v || [skip containsObject:l])
            continue;
        if (([l isEqualToString:@"referer"] || [l isEqualToString:@"origin"]) && [v hasPrefix:@"http://"])
            v = [@"https://" stringByAppendingString:[v substringFromIndex:7]];
        [_request addValue:v forHTTPHeaderField:k];
    }
    const char *te = pt_web_header(&q, "Transfer-Encoding"), *cl = pt_web_header(&q, "Content-Length");
    if (te) {
        answer(_fd, 411, @"Send the form again (chunked uploads are not supported).");
        free(head);
        return;
    }
    if (cl) {
        char *stop;
        unsigned long long want = strtoull(cl, &stop, 10);
        if (*stop || want > (64u << 20)) {
            answer(_fd, 413, @"The upload is too large for the gateway.");
            free(head);
            return;
        }
        NSMutableData *b = [NSMutableData dataWithBytes:head + end length:MIN(n - end, (size_t)want)];
        while (b.length < want) {
            uint8_t chunk[65536];
            ssize_t r = read(_fd, chunk, MIN(sizeof chunk, (size_t)(want - b.length)));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            [b appendBytes:chunk length:(NSUInteger)r];
        }
        if (b.length < want) {
            free(head);
            return;
        }
        _request.HTTPBody = b;
    }
    free(head);
    NSURLSessionConfiguration *cfg=configuration();
    if (!cfg) { answer(_fd,503,@"Protected networking is unavailable."); return; }
    NSURLSession *session = [NSURLSession sessionWithConfiguration:cfg delegate:self delegateQueue:nil];
    [[session dataTaskWithRequest:_request] resume];
    dispatch_semaphore_wait(_done, DISPATCH_TIME_FOREVER);
    [session finishTasksAndInvalidate];
    if (_render) {
        uint8_t *page = NULL;
        size_t length = 0;
        char *moved = NULL;
        int r = pt_web_page(_request.URL.absoluteString.UTF8String, _profile, &page, &length, &moved);
        if (r == 1)
            reply(_fd, 302, nil, NULL, 0, @(moved));
        else if (!r) {
            NSString *type = @"text/html; charset=utf-8";
            NSData *data = [NSData dataWithBytesNoCopy:page length:length freeWhenDone:NO];
            if (_profile == PT_WEB_MAC_IE5) data = pt_classic_html(data, &type);
            reply(_fd, 200, type, data.bytes, data.length, nil);
        }
        else
            answer(_fd, 502, [NSString stringWithFormat:@"%@ could not be shown by the Mac.", host]);
        free(page);
        free(moved);
        return;
    }
    static int trace = -1;
    if (trace < 0)
        trace = pt_env_flag("PT_WEB_TRACE");
    if (trace || (_error && _response &&
                  !_short)) /* a failure after the head reaches the session log; PT_WEB_TRACE=1: every request */
        NSLog(@"web: %@ %@ (browser profile %d) -> %ld %@, %lld bytes streamed%@", _request.HTTPMethod,
              _request.URL.absoluteString, _profile, (long)_response.statusCode, _response.MIMEType ?: @"-", _sent,
              _error ? [@", error: " stringByAppendingString:_error.localizedDescription] : @"");
    if (!_response) {
        answer(_fd, 502,
               [NSString stringWithFormat:@"%@ could not be reached: %@", host,
                                          _error.localizedDescription ?: @"no answer"]);
        return;
    }
    if (!_buffer)
        return;
    NSString *type = nil, *mime = _response.MIMEType.lowercaseString;
    NSData *body = _body;
    if ([mime hasPrefix:@"image/"]) {
        NSData *t = transcode(_body, &type);
        if (t)
            body = t;
        else
            type = nil;
    } else if (!(_body.length >= 6 && !memcmp(_body.bytes, "bplist", 6))) {
        _body.length = pt_web_downgrade(_body.mutableBytes, _body.length); /* a binary plist has counted strings */
        static int edit = -1; /* PT_WEB_EDIT=0: pages as before (A/B) */
        if (edit < 0)
            edit = !getenv("PT_WEB_EDIT") || atoi(getenv("PT_WEB_EDIT")) != 0;
        size_t m = 0;
        uint8_t *h = edit && [mime isEqualToString:@"text/html"] ? pt_web_html(_body.bytes, _body.length, _profile, &m) : NULL;
        if (h) /* lazy images and <noscript>: the page's scripts will not run in an old Safari */
            body = [NSData dataWithBytesNoCopy:h length:m freeWhenDone:YES];
    }
    if ([self sendHead:(long long)body.length type:type])
        send_all(_fd, body.bytes, body.length);
}
@end
/* Starts the web gateway on a loopback port: old browsers in the guest fetch http:// pages through it, the Mac
 * fetches them over HTTPS. */
uint16_t pt_web_start(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_in a = {.sin_len = sizeof a, .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t l = sizeof a;
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) || bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 64) ||
        getsockname(fd, (struct sockaddr *)&a, &l)) {
        close(fd);
        return 0;
    }
    [NSThread detachNewThreadWithBlock:^{ /* lives as long as the engine */
                                          for (;;) {
                                              int c = accept(fd, NULL, NULL);
                                              if (c < 0) {
                                                  if (errno == EINTR || errno == ECONNABORTED)
                                                      continue;
                                                  break;
                                              }
                                              int one = 1;
                                              struct timeval t = {60, 0};
                                              (void)fcntl(c, F_SETFD, FD_CLOEXEC);
                                              setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
                                              setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
                                              setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
                                              [NSThread detachNewThreadWithBlock:^{
                                                  @autoreleasepool {
                                                      [[[PtWebLink alloc] initWithSocket:c] run];
                                                  }
                                                  close(c);
                                              }];
                                          } /* a thread each: links block */
    }];
    return ntohs(a.sin_port);
}
