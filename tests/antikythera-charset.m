/* SPDX-License-Identifier: GPL-2.0-or-later */
#import "../src/antikythera/charset.h"
#include <assert.h>
static NSString *const marker = @"<meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\">";
static void probe(NSString *body, NSString *label, NSStringEncoding encoding, NSString *expected) {
    NSString *type = @"text/html; charset=utf-8";
    NSData *in = [[marker stringByAppendingString:body] dataUsingEncoding:NSUTF8StringEncoding];
    NSData *out = pt_classic_html(in, &type);
    assert([type isEqualToString:[@"text/html; charset=" stringByAppendingString:label]]);
    NSString *received = [[NSString alloc] initWithData:out encoding:encoding];
    assert([received hasSuffix:expected] && [received containsString:[@"charset=" stringByAppendingString:label]]);
    if (encoding==NSUTF8StringEncoding) assert([in isEqual:out]);
}
int main(void) {
    @autoreleasepool {
        probe(@"<p>café 船🚢</p>", @"macintosh", NSMacOSRomanStringEncoding, @"<p>café &#33337;&#128674;</p>");
        NSStringEncoding cy = CFStringConvertEncodingToNSStringEncoding(kCFStringEncodingMacCyrillic);
        probe(@"<p>Ёж 船</p>", @"x-mac-cyrillic", cy, @"<p>Ёж &#33337;</p>");
        probe(@"<input name=\"n4\" value=\"Ёж\">", @"utf-8", NSUTF8StringEncoding, @"<input name=\"n4\" value=\"Ёж\">");
        probe(@"<style>.x{background:url(船)}</style>", @"utf-8", NSUTF8StringEncoding, @"<style>.x{background:url(船)}</style>");
        probe(@"<script>var x='船';</script>", @"utf-8", NSUTF8StringEncoding, @"<script>var x='船';</script>");
        NSString *longText=[@"a" stringByPaddingToLength:8200 withString:@"a" startingAtIndex:0];
        probe([longText stringByAppendingString:@"🚢"], @"macintosh", NSMacOSRomanStringEncoding, [longText stringByAppendingString:@"&#128674;"]);
    }
    puts("PASS MacRoman, MacCyrillic, astral NCR, chunk boundaries, CSS, script and forms");
}
