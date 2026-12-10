#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds Ptolemy Tools for Mac OS X 10.2 and 10.3 (build/legacy), inside Tiger PPC with the same extracted compiler as
# guest/build-tiger.sh. The sources are the same; what differs is how they are built:
#   - deployment target 10.2 (PT_DEPLOYMENT_TARGET, guest/toolchain/ppc-cc);
#   - -mlong-double-64: 10.2 and 10.3.0 have none of libSystem's ...$LDBL128 entries that a 128-bit long double makes
#     printf and its family bind to;
#   - -static-libgcc: neither has /usr/lib/libgcc_s.1.dylib;
#   - no -fobjc-exceptions: the Objective-C runtime of 10.2 has no objc_exception_* (Agent.m uses NS_DURING).
# The medium is made on the host with tools/build-guest-media.py --binaries build/legacy --legacy: it points the
# binaries' /usr/lib/libmx.A.dylib, which 10.2 lacks, at /usr/lib/libm.dylib (u531).
set -eu
cd "$(dirname "$0")/.."
case "$(uname -s):$(uname -m)" in Darwin:ppc|Darwin:Power*) ;; *) echo 'Run inside Tiger PPC.' >&2; exit 2;; esac
: "${PT_TIGER_CC:?Set PT_TIGER_CC to the extracted devkit bin/ppc-cc}"
PT_DEPLOYMENT_TARGET=10.2; export PT_DEPLOYMENT_TARGET
common='-std=gnu99 -O2 -Wall -Wextra -fno-common -mlong-double-64 -static-libgcc'
app=build/legacy/PtolemyAgent.app/Contents
mkdir -p "$app/MacOS" "$app/Resources"
"$PT_TIGER_CC" $common -Iinclude -Isrc/optics guest/agent/worker.c guest/agent/call.S src/optics/diagnostics.c \
    -framework CoreFoundation -o "$app/Resources/ptolemy-agent-worker"
"$PT_TIGER_CC" $common guest/agent/Agent.m -framework Cocoa -framework ApplicationServices -o "$app/MacOS/PtolemyAgent"
sed 's|<key>LSMinimumSystemVersion</key><string>10.4</string>|<key>LSMinimumSystemVersion</key><string>10.2</string>|' \
    guest/agent/Info.plist > "$app/Info.plist"
grep -q '<string>10.2</string>' "$app/Info.plist"
"$PT_TIGER_CC" $common -nostartfiles -Wl,-dylib -Wl,-ldylib1.o guest/dsp/ptdsp.c -framework ApplicationServices \
    -o build/legacy/ptdsp.dylib
# Ptolemy Video (guest/video), for Mac OS X 10.3.9 with QuickTime 7 only: QuickTime 6 of 10.2 and 10.3 has no
# GetImageDescriptionExtension (macho-check, u412), so install.py leaves the component out there. Check this one
# against the libraries of 10.3.9 and QuickTime 7, not those of the install CDs.
video='build/legacy/Ptolemy Video.component/Contents'
mkdir -p "$video/MacOS" "$video/Resources"
"$PT_TIGER_CC" $common -bundle -Iinclude guest/video/component.c guest/agent/call.S \
    -framework QuickTime -framework Carbon -o "$video/MacOS/Ptolemy Video"
python guest/video/make-rsrc.py "$video/Resources/Ptolemy Video.rsrc"
cp guest/video/Info.plist "$video/Info.plist"
echo 'Built build/legacy/PtolemyAgent.app.'
