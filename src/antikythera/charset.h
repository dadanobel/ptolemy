/* SPDX-License-Identifier: GPL-2.0-or-later */
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>

/* Serialize only generated, read-only HTML. Editable controls keep UTF-8:
 * IE's actual POST charset must be measured on a Classic guest. */
static NSData *pt_classic_html(NSData *utf8, NSString **type) {
    NSString *s = [[NSString alloc] initWithData:utf8 encoding:NSUTF8StringEncoding];
    NSString *marker = @"<meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\">";
    if (!s || ![s containsString:marker] || [s containsString:@"name=\"n"] || [s containsString:@"<textarea"])
        return utf8;
    /* HTML references are not decoded inside a raw style or script element. */
    for (NSString *tag in @[@"style", @"script"]) {
        NSRange rest = NSMakeRange(0, s.length);
        NSString *start = [@"<" stringByAppendingString:tag], *end = [NSString stringWithFormat:@"</%@>", tag];
        while (rest.length) {
            NSRange a = [s rangeOfString:start options:0 range:rest];
            if (a.location == NSNotFound) break;
            rest = NSMakeRange(NSMaxRange(a), s.length - NSMaxRange(a));
            NSRange b = [s rangeOfString:end options:0 range:rest];
            if (b.location == NSNotFound || ![[s substringWithRange:NSMakeRange(a.location, NSMaxRange(b)-a.location)] canBeConvertedToEncoding:NSASCIIStringEncoding])
                return utf8;
            rest = NSMakeRange(NSMaxRange(b), s.length-NSMaxRange(b));
        }
    }
    BOOL cyr = [s rangeOfCharacterFromSet:[NSCharacterSet characterSetWithRange:NSMakeRange(0x400, 256)]].location != NSNotFound;
    CFStringEncoding encoding = cyr ? kCFStringEncodingMacCyrillic : kCFStringEncodingMacRoman;
    NSString *name = cyr ? @"x-mac-cyrillic" : @"macintosh";
    s = [s stringByReplacingOccurrencesOfString:marker withString:[marker stringByReplacingOccurrencesOfString:@"utf-8" withString:name]];
    NSMutableData *out = [NSMutableData data];
    NSUInteger i = 0;
    while (i < s.length) {
        UInt8 bytes[4096];
        CFIndex used = 0;
        CFIndex chars = CFStringGetBytes((__bridge CFStringRef)s, CFRangeMake(i, s.length-i), encoding, 0, false, bytes, sizeof bytes, &used);
        [out appendBytes:bytes length:used];
        i += chars;
        if (i == s.length || used == sizeof bytes) continue;
        unichar a = [s characterAtIndex:i++];
        uint32_t scalar = a;
        if (CFStringIsSurrogateHighCharacter(a) && i < s.length && CFStringIsSurrogateLowCharacter([s characterAtIndex:i])) {
            scalar = CFStringGetLongCharacterForSurrogatePair(a, [s characterAtIndex:i++]);
        }
        char ref[16];
        int n = snprintf(ref, sizeof ref, "&#%u;", scalar);
        [out appendBytes:ref length:n];
    }
    *type = [@"text/html; charset=" stringByAppendingString:name];
    return out;
}
