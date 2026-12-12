/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Only the dialing function is substituted. No connection to the Internet or to a LAN service. */
#import <AppKit/AppKit.h>
#import <Network/Network.h>
#import <Network/NSURLSession+Network.h>
#include "web.h"
#include <assert.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <unistd.h>
#import "test-egress.inc"
@interface PtWebLink : NSObject
- (instancetype)initWithSocket:(int)fd;
- (void)own:(const PtWebRoute *)route request:(const PtWebRequest *)q rest:(const char *)body length:(size_t)n;
@end
static void frame_response(NSString *sid, NSString *body) {
    NSData *data=[body dataUsingEncoding:NSASCIIStringEncoding];
    NSString *head=[NSString stringWithFormat:@"POST /_pt/l/%@?frame=1 HTTP/1.0\r\nHost: page.fixture.example\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: %lu\r\n\r\n",sid,(unsigned long)data.length];
    NSMutableData *raw=[[head dataUsingEncoding:NSASCIIStringEncoding] mutableCopy];
    PtWebRequest q; PtWebRoute route;
    assert(!pt_web_parse(raw.mutableBytes,raw.length,&q) && pt_web_route(&q,&route)==PT_WEB_LIVE);
    int fd[2]; assert(!socketpair(AF_UNIX,SOCK_STREAM,0,fd));
    PtWebLink *link=[[PtWebLink alloc] initWithSocket:fd[0]];
    [link own:&route request:&q rest:data.bytes length:data.length];
    shutdown(fd[0],SHUT_WR);
    NSMutableData *reply=[NSMutableData data]; char buf[2048]; ssize_t n;
    while ((n=read(fd[1],buf,sizeof buf))>0) [reply appendBytes:buf length:(NSUInteger)n];
    NSString *text=[[NSString alloc] initWithData:reply encoding:NSUTF8StringEncoding];
    assert([text containsString:@"200 OK"] && [text containsString:@"text/html; charset=utf-8"] &&
           [text containsString:@"<textarea id=\"pt-packet\">&lt;update "] && [text containsString:@"Changed"] &&
           ![text containsString:@"<script"]);
    close(fd[0]);close(fd[1]);
}
static atomic_uint documents,denied,images,frames,fetches;
static int fixture_dial(const char *host,unsigned port,bool numeric) {
    if (!strcmp(host,"private.fixture.example")) {
        struct sockaddr_in blocked={.sin_family=AF_INET,.sin_addr.s_addr=htonl(0x0a000001)};
        assert(!public_ip((void *)&blocked));atomic_fetch_add(&denied,1);return -1;
    }
    if (numeric || port!=80 || strcmp(host,"page.fixture.example")) return -1;
    int s[2];
    if (socketpair(AF_UNIX,SOCK_STREAM,0,s)) return -1;
    int end=s[1];
    dispatch_async(dispatch_get_global_queue(0,0),^{
        char req[4096];size_t n=0;
        while(n+1<sizeof req && read(end,req+n,1)==1) { req[++n]=0;if(strstr(req,"\r\n\r\n")) break;}
        const char *body="ok", *type="text/plain";
        if (strstr(req,"GET /page ")) {
            type="text/html";atomic_fetch_add(&documents,1);
            body="<title>Antikythera</title><button id='press'>Count</button><p id='status'>Start</p><img src='/icon'>"
                  "<iframe src='/frame'></iframe><script>press.onclick=function(){document.getElementById('status').textContent='Changed'};"
                  "fetch('/note');fetch('http://private.fixture.example/blocked').catch(function(){})</script>";
        } else if (strstr(req,"GET /icon ")) atomic_fetch_add(&images,1);
        else if (strstr(req,"GET /frame ")) {atomic_fetch_add(&frames,1);type="text/html";body="<p>Frame</p>";}
        else if (strstr(req,"GET /note ")) atomic_fetch_add(&fetches,1);
        char head[200];int k=snprintf(head,sizeof head,"HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",type,strlen(body));
        send(end,head,k,0);send(end,body,strlen(body),0);close(end);
    });
    return s[0];
}
static NSString *part(NSString *html,NSString *pattern) {
    NSRegularExpression *re=[NSRegularExpression regularExpressionWithPattern:pattern options:0 error:NULL];
    NSTextCheckingResult *m=[re firstMatchInString:html options:0 range:NSMakeRange(0,html.length)];
    assert(m);return [html substringWithRange:[m rangeAtIndex:1]];
}
int main(void) { @autoreleasepool {
    [NSApplication sharedApplication];[NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    setenv("PT_ANTIKYTHERA","1",1);
    nw_proxy_config_t proxy=pt_web_egress();assert(proxy && !nw_proxy_config_get_failover_allowed(proxy));
    NSURLSessionConfiguration *cfg=NSURLSessionConfiguration.ephemeralSessionConfiguration;cfg.proxyConfigurations=@[proxy];
    __block int sessionOK=0;__block BOOL finished=NO;
    NSURLSession *s=[NSURLSession sessionWithConfiguration:cfg];
    [[s dataTaskWithURL:[NSURL URLWithString:@"http://page.fixture.example/check"] completionHandler:^(NSData *data,NSURLResponse *r,NSError *e){
        (void)r;dispatch_async(dispatch_get_main_queue(),^{sessionOK=!e && [[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] isEqual:@"ok"];});
    }] resume];
    dispatch_async(dispatch_get_global_queue(0,0),^{
        uint8_t *bytes=NULL;size_t n=0;char *moved=NULL;
        assert(!pt_web_page("http://page.fixture.example/page",2,&bytes,&n,&moved));
        NSString *html=[[NSString alloc] initWithBytes:bytes length:n encoding:NSUTF8StringEncoding];free(bytes);
        assert([html containsString:@">Start</span>"]);
        NSString *sid=part(html,@"action=\"/_pt/f/([0-9a-f]+)\"");
        NSString *key=part(html,@"name=\"auth\" value=\"([0-9A-Fa-f]+)\"");
        NSString *g=part(html,@"name=\"g\" value=\"([0-9]+)\"");
        NSString *button=part(html,@"name=\"c([0-9]+)\"");
        NSString *cmd=[NSString stringWithFormat:@"{\"g\":%@,\"rev\":0,\"auth\":\"%@\",\"fields\":{},\"checks\":[],\"op\":1,\"seq\":1,\"click\":{\"id\":%@,\"x\":3,\"y\":3}}",g,key,button];
        char *loc=NULL;
        assert(pt_web_post(sid.UTF8String,"other.fixture.example",cmd.UTF8String,&loc)<0 && !loc);
        assert(pt_web_poll(sid.UTF8String,"page.fixture.example","{\"g\":1,\"auth\":\"wrong\"}",&bytes,&n)<0);
        assert(!pt_web_poll(sid.UTF8String,"page.fixture.example",cmd.UTF8String,&bytes,&n) && n);
        NSString *xml=[[NSString alloc] initWithBytes:bytes length:n encoding:NSUTF8StringEncoding];free(bytes);
        assert([xml containsString:@"Changed"] && [xml containsString:@"<update"]);
        frame_response(sid,[NSString stringWithFormat:@"auth=%@&g=%@&rev=0",key,g]);
        NSLog(@"PASS legacy frame POST, private page, origin/key enforcement, native WK action and XML update");
        dispatch_async(dispatch_get_main_queue(),^{finished=YES;});
    });
    NSDate *end=[NSDate dateWithTimeIntervalSinceNow:48];
    while ((!finished || !sessionOK || !denied) && end.timeIntervalSinceNow>0)
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.02]];
    printf("URLSession=%d WK=%d docs=%u iframe=%u image=%u fetch=%u private-denials=%u\n",sessionOK,finished,documents,frames,images,fetches,denied);
    return sessionOK && finished && documents && frames && images && fetches && denied ? 0:1;
}}
