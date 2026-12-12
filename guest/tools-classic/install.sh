#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Puts Ptolemy Tools Classic into a COPY of a Mac OS 9 disk image; the image given is only read.
#   install.sh IMAGE COPY [RSRC]     RSRC: build.sh's "Ptolemy Tools.rsrc" (default: build/tools-classic under the tree)
# On macOS: hdiutil mounts the copy, the extension is an empty file with the resource fork (..namedfork/rsrc), type
# 'INIT' and creator 'ptol' (com.apple.FinderInfo), in "System Folder/Extensions". A raw image must be named .cdr.
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=$1 dst=$2 rsrc=${3:-"$here/../../build/tools-classic/Ptolemy Tools.rsrc"}
if [ ! -f "$src" ] || [ -z "$dst" ] || [ -e "$dst" ] || [ ! -f "$rsrc" ]; then
    echo "usage: install.sh IMAGE COPY [RSRC]   (COPY must not exist)" >&2
    exit 2
fi
cp -c "$src" "$dst" 2>/dev/null || cp "$src" "$dst" # an APFS clone where it can be (4 GB images, the SSD)
mnt=$(mktemp -d)
hdiutil attach -nobrowse -noautoopen -owners off -mountpoint "$mnt" "$dst" >/dev/null
trap 'hdiutil detach "$mnt" >/dev/null; rmdir "$mnt"' EXIT
ext="$mnt/System Folder/Extensions"
if [ ! -d "$ext" ]; then
    echo "install.sh: no System Folder/Extensions on the volume of $dst" >&2
    exit 1
fi
: >"$ext/Ptolemy Tools"
cat "$rsrc" >"$ext/Ptolemy Tools/..namedfork/rsrc"
xattr -wx com.apple.FinderInfo 494E495470746F6C000000000000000000000000000000000000000000000000 "$ext/Ptolemy Tools"
echo "installed: $(ls -l "$ext/Ptolemy Tools/..namedfork/rsrc" | awk '{print $5}') bytes of resources in $dst"
