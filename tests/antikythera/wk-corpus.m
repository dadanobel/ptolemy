/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Local, independent WKWebView round trip. The content filter blocks network
 * requests; generated assets are supplied from the snapshot in memory. */
#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#include <stdio.h>

static void die(NSString *message) {
    fprintf(stderr, "%s\n", message.UTF8String);
    exit(2);
}
static void spin(BOOL (^finished)(void)) {
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:12];
    while (!finished()) {
        if (end.timeIntervalSinceNow <= 0) die(@"WebKit did not complete a local operation in 12 seconds");
        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
    }
}
static NSString *readText(NSString *path) {
    NSError *err = nil;
    NSString *s = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:&err];
    if (!s) die(err.localizedDescription);
    return s;
}
@interface Loading : NSObject <WKNavigationDelegate>
@property BOOL ready;
@end
@implementation Loading
- (void)webView:(WKWebView *)v didFinishNavigation:(WKNavigation *)n { (void)v; (void)n; self.ready = YES; }
- (void)webView:(WKWebView *)v didFailNavigation:(WKNavigation *)n withError:(NSError *)e { (void)v; (void)n; die(e.localizedDescription); }
- (void)webView:(WKWebView *)v didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e { (void)v; (void)n; die(e.localizedDescription); }
@end
static void loadPage(WKWebView *v, Loading *l, NSString *html) {
    l.ready = NO;
    [v loadHTMLString:html baseURL:[NSURL URLWithString:@"http://fixture.invalid/"]];
    spin(^BOOL{ return l.ready; });
}
static id js(WKWebView *v, NSString *body, NSDictionary *args, WKContentWorld *world) {
    __block BOOL done=NO;
    __block id value=nil;
    [v callAsyncJavaScript:body arguments:args inFrame:nil inContentWorld:world completionHandler:^(id result,NSError *error) {
        if (error) die(error.localizedDescription);
        value=result; done=YES;
    }];
    spin(^BOOL{return done;});
    return value;
}
static NSData *shot(WKWebView *v) {
    __block NSImage *image=nil;
    WKSnapshotConfiguration *opts=[WKSnapshotConfiguration new];
    opts.afterScreenUpdates=YES;
    [v takeSnapshotWithConfiguration:opts completionHandler:^(NSImage *img,NSError *error){
        if (!img) die(error.localizedDescription);
        image=img;
    }];
    spin(^BOOL{return image!=nil;});
    CGImageRef cg=[image CGImageForProposedRect:NULL context:nil hints:nil];
    if (!cg) die(@"WebKit returned no frame");
    NSMutableData *data=[NSMutableData dataWithLength:560*320*4];
    CGColorSpaceRef space=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c=CGBitmapContextCreate(data.mutableBytes,560,320,8,560*4,space,kCGImageAlphaPremultipliedLast|kCGBitmapByteOrder32Big);
    if (!c) die(@"Cannot make comparison buffer");
    CGContextSetRGBFillColor(c,1,1,1,1);
    CGContextFillRect(c,CGRectMake(0,0,560,320));
    CGContextDrawImage(c,CGRectMake(0,0,560,320),cg);
    CGContextRelease(c); CGColorSpaceRelease(space);
    return data;
}
int main(int argc,const char **argv) {
    if (argc<3) die(@"Usage: wk-corpus SOURCE_ROOT FILE.html ...");
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    NSString *root=@(argv[1]);
    NSString *mirror=readText([root stringByAppendingPathComponent:@"src/antikythera/mirror.js"]);
    NSString *client=readText([root stringByAppendingPathComponent:@"src/antikythera/client.js"]);
    WKWebViewConfiguration *conf=[WKWebViewConfiguration new];
    conf.websiteDataStore=[WKWebsiteDataStore nonPersistentDataStore];
    NSURL *storeURL=[NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString]];
    WKContentRuleListStore *store=[WKContentRuleListStore storeWithURL:storeURL];
    __block WKContentRuleList *rule=nil;
    [store compileContentRuleListForIdentifier:@"offline" encodedContentRuleList:@"[{\"trigger\":{\"url-filter\":\"^[a-z]+:\"},\"action\":{\"type\":\"block\"}},{\"trigger\":{\"url-filter\":\"^data:image/\"},\"action\":{\"type\":\"ignore-previous-rules\"}}]"
                        completionHandler:^(WKContentRuleList *r,NSError *e){if(!r)die(e.localizedDescription);rule=r;}];
    spin(^BOOL{return rule!=nil;});
    [conf.userContentController addContentRuleList:rule];
    NSRect viewport=NSMakeRect(0,0,560,320);
    WKWebView *v=[[WKWebView alloc] initWithFrame:viewport configuration:conf];
    NSWindow *win=[[NSWindow alloc] initWithContentRect:viewport styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    win.contentView=v; win.ignoresMouseEvents=YES; win.alphaValue=0; [win orderBack:nil];
    Loading *l=[Loading new];v.navigationDelegate=l;
    WKContentWorld *world=[WKContentWorld worldWithName:@"antikythera-corpus"];
    NSString *gif=@"data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7";
    puts("case\tprofile\tviewport_pixels_pct\tink_pct\tink_pixels\ttext_chars\timage_count");
    for (int arg=2;arg<argc;arg++) @autoreleasepool {
        NSString *path=@(argv[arg]), *source=readText(path);
        for (NSNumber *profile in @[@(-1), @0, @2]) {
            loadPage(v,l,source);
            js(v,mirror,@{},world);
            js(v,@"await document.fonts.ready; return true",@{},world);
            NSData *before=shot(v);
            NSDictionary *r=js(v,@"var s=__antikythera.snapshot(o); return {html:s.html, rasters:await __antikythera.rasters(s.svg)};",
                @{@"o":@{@"profile":profile,@"gen":@1,@"sid":@"test"}},world);
            NSString *html=r[@"html"];
            for (NSDictionary *pic in r[@"rasters"]) {
                NSString *src=[NSString stringWithFormat:@"/_pt/r/test/1/%@.png",pic[@"id"]];
                html=[html stringByReplacingOccurrencesOfString:src withString:pic[@"png"]];
            }
            html=[html stringByReplacingOccurrencesOfString:@"/_pt/t.gif" withString:gif];
            html=[html stringByReplacingOccurrencesOfString:@"/_pt/play.gif" withString:gif];
            html=[html stringByReplacingOccurrencesOfString:@"<script type=\"text/javascript\" src=\"/_pt/client.js\"></script>"
                        withString:[NSString stringWithFormat:@"<script>%@</script>",client]];
            loadPage(v,l,html);
            NSNumber *chars=js(v,@"await document.fonts.ready; return document.querySelector('#pt').innerText.trim().length;",@{},world);
            NSData *after=shot(v);
            const uint8_t *a=before.bytes,*b=after.bytes;
            size_t ink=0,bad=0;
            for (size_t i=0;i<before.length;i+=4) {
                int delta=0,white=0;
                for(unsigned k=0;k<3;k++) {delta+=abs(a[i+k]-b[i+k]);white+=510-a[i+k]-b[i+k];}
                ink+=white>24;bad+=delta>96;
            }
            if (ink<1000 || chars.unsignedIntegerValue==0) die(@"Empty frame or missing selectable text");
            printf("%s\t%d\t%.3f\t%.3f\t%zu\t%lu\t%lu\n",path.stringByDeletingLastPathComponent.lastPathComponent.UTF8String,profile.intValue,
                   100.-100.*bad/(560*320),100.-100.*bad/ink,ink,(unsigned long)chars.unsignedIntegerValue,(unsigned long)[r[@"rasters"] count]);
            fflush(stdout);
        }
    }
    [win orderOut:nil];
    [[NSFileManager defaultManager] removeItemAtURL:storeURL error:NULL];
    return 0;
}
