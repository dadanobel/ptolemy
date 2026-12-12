/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the guest-to-WebKit type boundary without opening sockets or evaluating any script. */
#import <Foundation/Foundation.h>
#include "web.h"
#include <assert.h>

static uint32_t state = 0x4a13d70e;
static uint8_t next_byte(void) {
    state = state * 1664525u + 1013904223u;
    return state >> 24;
}

int main(void) {
    for (unsigned i = 0; i < 10000; i++) @autoreleasepool {
        char body[240], target[80];
        unsigned end = 0, node = 1 + next_byte();
        end += snprintf(body, sizeof body, "g=7&rev=3&op=2&seq=1&node=%u&n%u=", node, node);
        unsigned bytes = next_byte() % 49;
        for (unsigned j = 0; j < bytes; j++) {
            snprintf(body + end, sizeof body - end, "%%%02X", next_byte());
            end += 3;
        }
        char *json = pt_web_post_json((const uint8_t *)body, end);
        assert(json);
        NSData *payload = [NSData dataWithBytesNoCopy:json length:strlen(json) freeWhenDone:YES];
        NSDictionary *event = [NSJSONSerialization JSONObjectWithData:payload options:0 error:NULL];
        NSString *key = [NSString stringWithFormat:@"%u", node];
        NSDictionary *fields = event[@"fields"];
        assert([event isKindOfClass:NSDictionary.class] && [event[@"g"] isEqual:@7] && [event[@"node"] isEqual:@(node)]);
        assert([fields isKindOfClass:NSDictionary.class] && fields.count == 1 && [fields[key] isKindOfClass:NSString.class]);
        assert([event[@"checks"] isKindOfClass:NSArray.class] && !event[@"click"]);
        unsigned sid=next_byte(), rev=1+next_byte();
        snprintf(target,sizeof target,"/_pt/r/%x/%u/%u.png",sid,rev,node);
        PtWebRequest q={.target=target,.method="GET"}; PtWebRoute route;
        assert(pt_web_route(&q,&route)==PT_WEB_RASTER && route.gen==rev && route.node==node);
        target[strlen(target)-1]='x';
        assert(pt_web_route(&q,&route)==PT_WEB_BAD);
    }
    puts("PASS 10000 deterministic forms and 20000 route decisions, Foundation JSON type oracle");
    return 0;
}
