/* SPDX-License-Identifier: GPL-2.0-or-later */
#import "../../src/antikythera/font-html.h"
int main(void) {
    @autoreleasepool {
        NSData *input = [[NSFileHandle fileHandleWithStandardInput] readDataToEndOfFile];
        NSDictionary *snapshot = [NSJSONSerialization JSONObjectWithData:input options:0 error:NULL];
        if (![snapshot isKindOfClass:NSDictionary.class])
            return 2;
        NSString *html = pt_web_font_html(snapshot[@"html"], snapshot[@"fonts"]);
        [[NSFileHandle fileHandleWithStandardOutput] writeData:[html dataUsingEncoding:NSUTF8StringEncoding]];
    }
}
