/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A page's web fonts for browsers that cannot load them: each face subset to the characters the page uses, as a
 * TrueType data URL in a style element before </head>. At most four faces and 8 MiB of page; returns html unchanged
 * otherwise. */
#import <Foundation/Foundation.h>
NSString *pt_web_font_html(NSString *html, NSArray *faces);
