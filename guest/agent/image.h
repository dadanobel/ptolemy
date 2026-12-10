/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A system function looked up by name, on every Mac OS X from 10.2: dlopen and dlsym come with 10.3, dyld's own calls
 * are in all of them. The name carries the linker's underscore ("_CGMainDisplayID"); the lookup is over every loaded
 * image, so a function of an umbrella framework's part is found too. */
#ifndef PT_IMAGE_H
#define PT_IMAGE_H
#include <mach-o/dyld.h>
/* dyld's calls are deprecated on the host (from 10.4/10.5); the host tests include this file too */
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
static inline int pt_image(const char *path) {
    return NSAddImage(path, NSADDIMAGE_OPTION_RETURN_ON_ERROR) != 0;
}
static inline void *pt_symbol(const char *name) {
    return NSIsSymbolNameDefined(name) ? NSAddressOfSymbol(NSLookupAndBindSymbol(name)) : 0;
}
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#endif
