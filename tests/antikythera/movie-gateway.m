/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the routing and response path on a socketpair. No WebView or
 * Internet request. */
#import "../../src/antikythera_macos.m"
#include <assert.h>
#include <sys/socket.h>
#include <unistd.h>

@interface PtWebLink : NSObject
- (instancetype)initWithSocket:(int)fd;
- (void)own:(const PtWebRoute *)route request:(const PtWebRequest *)request rest:(const char *)rest length:(size_t)have;
@end
@interface FixtureView : NSObject
@property(nonatomic) NSURL *URL;
@end
@implementation FixtureView
@end

static NSData *response(NSString *method, NSString *host, unsigned gen, NSString *range) {
    NSString *head =
            [NSString stringWithFormat:@"%@ /_pt/m/1234/%u/3 HTTP/1.0\r\nHost: %@\r\n%@\r\n", method, gen, host,
                                       range ? [NSString stringWithFormat:@"Range: %@\r\n", range] : @""];
    NSMutableData *buf = [[head dataUsingEncoding:NSASCIIStringEncoding] mutableCopy];
    PtWebRequest request;
    PtWebRoute route;
    assert(!pt_web_parse(buf.mutableBytes, buf.length, &request));
    assert(pt_web_route(&request, &route) == PT_WEB_MEDIA);
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    PtWebLink *link = [[PtWebLink alloc] initWithSocket:pair[0]];
    [link own:&route request:&request rest:"" length:0];
    shutdown(pair[0], SHUT_WR);
    NSMutableData *result = [NSMutableData data];
    char bytes[4096];
    ssize_t n;
    while ((n = read(pair[1], bytes, sizeof bytes)) > 0)
        [result appendBytes:bytes length:(NSUInteger)n];
    assert(n == 0);
    close(pair[0]);
    close(pair[1]);
    return result;
}
static void verify(NSData *data, unsigned code, NSString *range, NSUInteger size, NSData *body) {
    NSData *sep = [@"\r\n\r\n" dataUsingEncoding:NSASCIIStringEncoding];
    NSRange cut = [data rangeOfData:sep options:0 range:NSMakeRange(0, data.length)];
    assert(cut.location != NSNotFound);
    NSString *h = [[NSString alloc] initWithData:[data subdataWithRange:NSMakeRange(0, cut.location)]
                                        encoding:NSASCIIStringEncoding];
    assert(([h hasPrefix:[NSString stringWithFormat:@"HTTP/1.0 %u ", code]]));
    if (code == 404)
        return;
    assert([h containsString:@"Cache-Control: no-store"] && [h containsString:@"Accept-Ranges: bytes"]);
    assert(([h containsString:[NSString stringWithFormat:@"Content-Length: %lu", (unsigned long)size]]));
    if (range)
        assert([h containsString:range]);
    assert([[data subdataWithRange:NSMakeRange(NSMaxRange(cut), data.length - NSMaxRange(cut))] isEqual:body]);
}
int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc != 2)
            return 2;
        NSData *input = [NSData dataWithContentsOfFile:@(argv[1])];
        assert(input);
        NSDictionary *record = @{@"id" : @3, @"bytes" : [input base64EncodedStringWithOptions:0]};
        NSDictionary *cache = pt_qt_capture_movies(@[ record ]);
        NSData *movie = cache[@3];
        assert([movie isKindOfClass:NSData.class] && movie.length);
        assert(pt_qt_capture_movies(@[ record, record, record ]).count == 0);
        assert([pt_qt_capture_movies(@[ @{@"id" : @3, @"bytes" : @"AA=="} ])[@3] isKindOfClass:NSString.class]);
        FixtureView *view = [FixtureView new];
        view.URL = [NSURL URLWithString:@"https://media.example.test/"];
        PtWebPage *page = [PtWebPage alloc]; /* skip init, which would start the browser */
        page.view = (WKWebView *)(id)view;
        page.sid = @"1234";
        page.owner = @"media.example.test";
        page.token = @"current";
        page.gen = 7;
        page.used = NSDate.timeIntervalSinceReferenceDate;
        page.movies = cache;
        pages = [NSMutableArray arrayWithObject:page];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            @autoreleasepool {
                NSString *host = @"media.example.test";
                verify(response(@"GET", host, 7, nil), 200, nil, movie.length, movie);
                verify(response(@"HEAD", host, 7, @"bytes=0-0"), 200, nil, movie.length, NSData.data);
                verify(response(@"GET", host, 7, @"bytes=16-31"), 206, @"Content-Range: bytes 16-31/", 16,
                       [movie subdataWithRange:NSMakeRange(16, 16)]);
                verify(response(@"GET", host, 7, @"bytes=99999999-"), 416, @"Content-Range: bytes */", 0, NSData.data);
                verify(response(@"GET", @"other.example.test", 7, nil), 404, nil, 0, nil);
                verify(response(@"GET", host, 8, nil), 404, nil, 0, nil);
                dispatch_sync(dispatch_get_main_queue(), ^{
                    page.token = nil;
                });
                verify(response(@"GET", host, 7, nil), 404, nil, 0, nil);
                printf("PASS: stored bytes, two-clip quota, GET/HEAD/ranges, origin, "
                       "generation and closed capability\n");
                dispatch_async(dispatch_get_main_queue(), ^{
                    CFRunLoopStop(CFRunLoopGetMain());
                });
            }
        });
        CFRunLoopRun();
        return 0;
    }
}
