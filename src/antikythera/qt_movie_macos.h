/* SPDX-License-Identifier: GPL-2.0-or-later */
#import <Foundation/Foundation.h>
#import "qt_movie.h"

/* Called only with the isolated writer's bounded inline byte records. No URL is resolved. */
static inline NSDictionary<NSNumber *, id> *pt_qt_capture_movies(NSArray *records) {
    NSMutableDictionary<NSNumber *, id> *movies = [NSMutableDictionary dictionary];
    if (records.count > 2)
        return movies;
    for (id item in records) {
        if (![item isKindOfClass:NSDictionary.class])
            continue;
        NSNumber *key = item[@"id"];
        NSString *b64 = item[@"bytes"];
        if (![key isKindOfClass:NSNumber.class] || key.longLongValue < 1 || key.longLongValue > 1000000000 ||
            ![b64 isKindOfClass:NSString.class] || !b64.length || b64.length > 1398104)
            continue;
        NSData *data = [[NSData alloc] initWithBase64EncodedString:b64 options:0];
        uint8_t *bytes = NULL;
        size_t size = 0;
        const char *error = data.length && data.length <= (1u << 20)
                                    ? pt_qt_movie(data.bytes, data.length, &bytes, &size)
                                    : "Invalid embedded clip (maximum 1 MiB).";
        if (error)
            movies[key] = @(error);
        else if (size > 2u << 20) {
            free(bytes);
            movies[key] = @"The indexed clip exceeds 2 MiB.";
        } else
            movies[key] = [NSData dataWithBytesNoCopy:bytes length:size freeWhenDone:YES];
    }
    return movies;
}
id pt_web_movie(NSString *sid, NSString *authority, unsigned gen, unsigned node);
