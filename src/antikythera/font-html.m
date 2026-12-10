/* SPDX-License-Identifier: GPL-2.0-or-later */
#import "font-html.h"
#include "font.h"
NSString *pt_web_font_html(NSString *html, NSArray *faces) {
    if (![faces isKindOfClass:NSArray.class] || !faces.count || faces.count > 4)
        return html;
    NSUInteger pageBytes = [html lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    const NSUInteger limit = 8u << 20;
    if (pageBytes >= limit)
        return html;
    NSString *separate = @"</style><style type=\"text/css\" id=\"pt-fonts\">";
    NSMutableString *css = [NSMutableString string];
    for (id entry in faces) {
        if (![entry isKindOfClass:NSDictionary.class])
            continue;
        NSString *src = entry[@"source"], *set = entry[@"chars"];
        NSNumber *number = entry[@"id"], *bold = entry[@"bold"], *italic = entry[@"italic"];
        if (![src isKindOfClass:NSString.class] || src.length > 700000 || ![set isKindOfClass:NSString.class] ||
            !set.length || set.length > 256 || ![number isKindOfClass:NSNumber.class] || number.unsignedIntValue < 1 ||
            number.unsignedIntValue > 4 || ![bold isKindOfClass:NSNumber.class] ||
            ![italic isKindOfClass:NSNumber.class])
            continue;
        NSData *data = [[NSData alloc] initWithBase64EncodedString:src options:0];
        uint16_t chars[256];
        [set getCharacters:chars range:NSMakeRange(0, set.length)];
        size_t len;
        uint8_t *sfnt = pt_web_font_subset(data.bytes, data.length, chars, set.length, &len);
        if (!sfnt)
            continue;
        NSData *font = [NSData dataWithBytesNoCopy:sfnt length:len freeWhenDone:YES];
        /* The rule outside its base64 data is ASCII and fits in 192 bytes. */
        if (4 * ((len + 2) / 3) + 192 + separate.length > limit - pageBytes - css.length)
            continue;
        [css appendFormat:
                        @"@font-face{font-family:PTWebFace%u;font-weight:%@;font-style:%@;src:url(data:font/ttf;base64,%@) format('truetype')}\n",
                        number.unsignedIntValue, bold.boolValue ? @"bold" : @"normal",
                        italic.boolValue ? @"italic" : @"normal", [font base64EncodedStringWithOptions:0]];
    }
    NSRange end = [html rangeOfString:@"</style></head>"];
    return css.length && end.location != NSNotFound
                   ? [html stringByReplacingCharactersInRange:NSMakeRange(end.location, 0) withString:[separate stringByAppendingString:css]]
                   : html;
}
