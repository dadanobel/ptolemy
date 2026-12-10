#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Run in the patched tree with the owner's original Macintosh Voodoo 5 CD.
set -eu
test "$#" = 1
t=$(mktemp -d)
mounted=
cleanup() {
    if [ -n "$mounted" ]; then hdiutil detach "$t/volume" || return; fi
    rm -rf "$t"
}
trap cleanup EXIT
mkdir "$t/volume"
python3 tools/pack-3dfx-classic.py "$1" "$t/3dfx-drivers.plist"
python3 tools/extract-3dfx-driver.py "$1" "$t/reference"
hdiutil create -quiet -size 32m -fs HFS+ -volname DriverTest "$t/test.dmg"
hdiutil attach -quiet -nobrowse -mountpoint "$t/volume" "$t/test.dmg"
mounted=1
mkdir -p "$t/volume/System Folder/Extensions" "$t/volume/System Folder/Control Panels"
cat > "$t/main.swift" <<'SWIFT'
import Foundation
let volume = URL(fileURLWithPath: CommandLine.arguments[1])
let archive = URL(fileURLWithPath: CommandLine.arguments[2])
do { try installClassicDrivers(volume, archive) } catch { print(error); exit(1) }
SWIFT
swiftc product/InstallCore.swift "$t/main.swift" -module-cache-path "$t/modules" -o "$t/install"
"$t/install" "$t/volume" "$t/3dfx-drivers.plist"
"$t/install" "$t/volume" "$t/3dfx-drivers.plist"
python3 - "$t" <<'PYBAD'
import plistlib, sys
from pathlib import Path
p = Path(sys.argv[1])
files = plistlib.loads((p / "3dfx-drivers.plist").read_bytes())
files["3dfx MacTools"]["finder"] = b"bad"
(p / "bad.plist").write_bytes(plistlib.dumps(files))
del files["3Dfx Rave"]
(p / "missing.plist").write_bytes(plistlib.dumps(files))
PYBAD
for bad in bad missing; do
    if "$t/install" "$t/volume" "$t/$bad.plist"; then exit 1; fi
done
hdiutil detach -quiet "$t/volume"
mounted=
hdiutil attach -quiet -readonly -nobrowse -mountpoint "$t/volume" "$t/test.dmg"
mounted=1
python3 - "$t" <<'PY'
import json, runpy, subprocess, sys
from pathlib import Path
t = Path(sys.argv[1])
os922 = runpy.run_path("tools/extract-3dfx-driver.py")["renderer_for_os922"]
for info in (t / "reference").glob("*.info"):
    ref = json.loads(info.read_text())
    name = ref["name"]
    folder = "Control Panels" if name == "3dfx MacTools" else "Extensions"
    guest = t / "volume" / "System Folder" / folder / name
    data = (t / "reference" / (name + ".data")).read_bytes()
    assert guest.read_bytes() == (os922(data) if name == "3dfx OpenGL Renderer" else data), name
    assert (guest / "..namedfork/rsrc").read_bytes() == (t / "reference" / (name + ".rsrc")).read_bytes(), name
    assert bytes.fromhex(subprocess.check_output(["/usr/bin/xattr", "-px", "com.apple.FinderInfo", guest], text=True))[:10] == bytes.fromhex(ref["finder_info_hex"])[:10], name
    print(name, "data, resource, type, creator, flags OK")
PY
