#!/bin/sh
# Build the macOS bridge with a fixture in place of the final connection. No external targets.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
(cd src/antikythera && xxd -i mirror.js && xxd -i client.js) > "$t/antikythera_scripts.inc"
sed -e '/^static void serve(/i\
static int fixture_dial(const char *, unsigned, bool);
' -e 's/int peer=dial_checked(host,/int peer=fixture_dial(host,/' src/antikythera/egress.m > "$t/test-egress.inc"
clang -fobjc-arc -mmacosx-version-min=15.0 -I"$t" -Iinclude -Isrc/antikythera tests/antikythera/host.m src/web_macos.m src/antikythera_macos.m src/web.c src/antikythera/qt_movie.c src/antikythera/font.c src/antikythera/font-html.m -framework CoreGraphics -framework CoreFoundation -framework CoreText -framework WebKit -framework AppKit -framework Foundation -framework ImageIO -framework Network -o "$t/test"
"$t/test"
