#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds Ptolemy Tools Classic: OUT/"Ptolemy Tools.rsrc", the resource fork of the Mac OS 9 extension (mkpef.py checks
# its own output). Needs a compiler and linker for 32-bit big-endian PowerPC ELF: zig (pip install ziglang), or a clang
# and ld.lld built with the PowerPC target (Xcode's are not).   build.sh [OUT]   default: build/tools-classic under the tree
# test-agent.c checks agent.c's logic on the host; build.sh runs it when the host has a C compiler.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-"$here/../../build/tools-classic"}
mkdir -p "$out"
# No floating point or AltiVec in agent.c's code: zig names CPU features in -mcpu, clang has flags of its own.
if command -v zig >/dev/null 2>&1; then
    cc="zig cc" ld="zig ld.lld" cpu="-mcpu=750-hard_float"
elif python3 -c 'import ziglang' 2>/dev/null; then
    cc="python3 -m ziglang cc" ld="python3 -m ziglang ld.lld" cpu="-mcpu=750-hard_float"
else
    cc=clang ld=ld.lld cpu="-mcpu=750 -msoft-float -mno-altivec"
fi
# agent.c: no data of its own (see mkpef.py), no calls the compiler makes up (memcpy), no tables for switches.
flags="-target powerpc-freestanding-eabi $cpu -fno-pic -ffreestanding -fno-builtin"
flags="$flags -fno-jump-tables -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables"
$cc -target powerpc-freestanding-eabi -I"$here" -c "$here/tools.S" -o "$out/tools.o"
$cc $flags -O2 -Wall -Wextra -Werror -I"$here" -c "$here/agent.c" -o "$out/agent.o"
printf 'SECTIONS { .text 0 : { *(.text*) } .data 0 : { *(.data*) } }\n' > "$out/tools.ld"
$ld --no-check-sections -T "$out/tools.ld" -e 0 -o "$out/tools.elf" "$out/tools.o" "$out/agent.o"
python3 "$here/mkpef.py" "$out/tools.elf" "$out/Ptolemy Tools.rsrc" "$out/tools.pef"
if command -v cc >/dev/null 2>&1; then
    cc -std=gnu11 -O1 -Wall -Wextra -Werror "$here/test-agent.c" -o "$out/test-agent" && "$out/test-agent"
fi
