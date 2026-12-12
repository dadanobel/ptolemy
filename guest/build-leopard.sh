#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds Ptolemy Tools (Ptolemy Agent.app) inside Leopard PPC with the compiler from your own Xcode for Leopard.
# Compiles only; the resulting bundle is packaged into PtolemyTools.dmg by tools/build-guest-media.py --binaries.
set -eu
cd "$(dirname "$0")/.."
case "$(uname -s):$(uname -m)" in Darwin:ppc|Darwin:Power*) ;; *) echo 'Run inside Leopard PPC.' >&2; exit 2;; esac
: "${PT_LEOPARD_CC:?Set PT_LEOPARD_CC to the Leopard devkit bin/powerpc-apple-darwin9-gcc}"
common='-std=gnu99 -O2 -Wall -Wextra -fno-common'
app=build/leopard/PtolemyAgent.app/Contents
mkdir -p "$app/MacOS" "$app/Resources"
"$PT_LEOPARD_CC" $common -Iinclude -Isrc/optics guest/agent/worker.c guest/agent/call.S src/optics/diagnostics.c \
    -framework CoreFoundation -o "$app/Resources/ptolemy-agent-worker"
"$PT_LEOPARD_CC" $common -fobjc-exceptions guest/agent/Agent.m -framework Cocoa -framework ApplicationServices \
    -o "$app/MacOS/PtolemyAgent"
cp guest/agent/Info.plist "$app/Info.plist"
# Status bar icons: solid black Ptolemy profile when on, the same with a red X when off.
cp guest/agent/PtolemyAgentOn.png "$app/Resources/PtolemyAgentOn.png"
cp guest/agent/PtolemyAgentOff.png "$app/Resources/PtolemyAgentOff.png"
echo "Built build/leopard/PtolemyAgent.app."
