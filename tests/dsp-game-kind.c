/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What Ptolemy Agent does with a program chosen in DrawSprocket Games, by Launch Services' flags for it. */
#include "../guest/agent/game_kind.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    enum {
        FILE_ = 0x1, /* kLSItemInfoIsPlainFile */
        PACKAGE = 0x2,
        APP = PT_LS_APPLICATION,
        NATIVE = PT_LS_NATIVE,
        CLASSIC = PT_LS_CLASSIC,
        PREFERS_NATIVE = 0x200,
        PREFERS_CLASSIC = PT_LS_PREFERS_CLASSIC
    };
    /* Bugdom 1.1.1 Demo (Game_Demos.toast): one file, PEF for PowerPC that imports InterfaceLib and DrawSprocketLib
     * and has neither a 'carb' nor a 'plst' resource - to Launch Services a Classic application. */
    assert(pt_game_kind(0, FILE_ | APP | CLASSIC) == PT_GAME_CLASSIC);
    /* Cro-Mag Rally 1.0.6: CFM with Carbon, runs either way and natively unless set otherwise in Get Info. */
    assert(pt_game_kind(0, FILE_ | APP | CLASSIC | NATIVE) == PT_GAME_NATIVE);
    assert(pt_game_kind(0, FILE_ | APP | CLASSIC | NATIVE | PREFERS_NATIVE) == PT_GAME_NATIVE);
    assert(pt_game_kind(0, FILE_ | APP | CLASSIC | NATIVE | PREFERS_CLASSIC) == PT_GAME_CLASSIC);
    /* A Mach-O application bundle. */
    assert(pt_game_kind(0, PACKAGE | APP | NATIVE) == PT_GAME_NATIVE);
    /* Not a program: a document, a folder, an application Launch Services knows no way to run, a file it could not
     * look at (-43, fnfErr). */
    assert(pt_game_kind(0, FILE_) == PT_GAME_INVALID);
    assert(pt_game_kind(0, PACKAGE | CLASSIC | NATIVE) == PT_GAME_INVALID);
    assert(pt_game_kind(0, FILE_ | APP) == PT_GAME_INVALID);
    assert(pt_game_kind(-43, FILE_ | APP | NATIVE) == PT_GAME_INVALID);
    /* Only DrawSprocket games: the library's name in the program's loader strings. */
    static const char cfm[] = "Joy!peffpwpc....InterfaceLib\0DrawSprocketLib\0", macho[] = "/System/Library/Frameworks/"
                                                                                 "DrawSprocket.framework/Versions/A/DrawSprocket",
                      other[] = "Joy!peffpwpc....InterfaceLib\0QD3DLib\0Draw Sprocket";
    assert(pt_uses_drawsprocket(cfm, sizeof cfm));
    assert(pt_uses_drawsprocket(macho, sizeof macho - 1));
    assert(!pt_uses_drawsprocket(other, sizeof other));
    assert(!pt_uses_drawsprocket(macho, 11) && !pt_uses_drawsprocket(0, 100));
    puts("PASS: DrawSprocket Games: a program without DrawSprocket is refused; a Mac OS 9 one goes to Classic, a Carbon or Mach-O one gets the shim, anything "
         "else is refused");
}
