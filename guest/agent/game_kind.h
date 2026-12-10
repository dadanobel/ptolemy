/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_GAME_KIND_H
#define PT_GAME_KIND_H
#include <string.h>
/* How Ptolemy Agent starts what the user chose in DrawSprocket Games, from what Launch Services says of it
 * (LSCopyItemInfoForURL: its result and the item's flags), as Finder decides. A program for Mac OS X - Mach-O, or CFM
 * with Carbon - is started with the DrawSprocket shim. One for Mac OS 9 only (CFM against InterfaceLib, such as
 * Bugdom 1.1; a 68K program), or a Carbon one set to open in Classic, is opened in Classic, whose DrawSprocket is
 * its own: Carbon's CFM launcher cannot run it and only reports a shared library error.
 * The flags are Launch Services' own, by value, so that this file needs no Mac OS X header (the test builds
 * anywhere); Agent.m checks them against LSInfo.h when it is compiled. */
enum {
    PT_LS_APPLICATION = 0x4,
    PT_LS_NATIVE = 0x80,
    PT_LS_CLASSIC = 0x100,
    PT_LS_PREFERS_CLASSIC = 0x400
};
enum PtGameKind {
    PT_GAME_INVALID,
    PT_GAME_NATIVE,
    PT_GAME_CLASSIC
};
static inline enum PtGameKind pt_game_kind(long result, unsigned long flags) {
    if (result || !(flags & PT_LS_APPLICATION))
        return PT_GAME_INVALID;
    if ((flags & PT_LS_PREFERS_CLASSIC) || ((flags & PT_LS_CLASSIC) && !(flags & PT_LS_NATIVE)))
        return PT_GAME_CLASSIC;
    return flags & PT_LS_NATIVE ? PT_GAME_NATIVE : PT_GAME_INVALID;
}
/* Only a game that uses DrawSprocket is started from the menu (owner 6.12): its code names the library - a Mach-O
 * program links DrawSprocket.framework, a CFM one imports DrawSprocketLib (both carry "DrawSprocket" in the loader's
 * strings). A program without it is refused before anything starts. */
static inline int pt_uses_drawsprocket(const void *code, unsigned long n) {
    static const char name[] = "DrawSprocket";
    const unsigned char *p = (const unsigned char *)code;
    unsigned long i, k = sizeof name - 1;
    for (i = 0; p && i + k <= n; i++)
        if (p[i] == 'D' && !memcmp(p + i, name, k))
            return 1;
    return 0;
}
#endif
