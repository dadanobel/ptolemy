#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Make a flat product resource from the verified Macintosh Voodoo 5 CD."""
import json
import plistlib
import runpy
import sys
from pathlib import Path

driver = runpy.run_path(str(Path(__file__).with_name("extract-3dfx-driver.py")))
image = driver["verified"](Path(sys.argv[1]).read_bytes(), driver["CD"], "CD")
parts = driver["read_parts"](image)
archive = {}
for name in driver["FILES"]:
    info = json.loads(parts[name + ".info"])
    data = parts[name + ".data"]
    if name == "3dfx OpenGL Renderer":
        data = driver["renderer_for_os922"](data)
    archive[name] = dict(data=data, resource=parts[name + ".rsrc"],
                         finder=bytes.fromhex(info["finder_info_hex"]))
output = Path(sys.argv[2])
fork = driver["verified"](parts["3dfx MacTools.rsrc"], driver["MACTOOLS"], "MacTools")
rom = driver["verified"](driver["rom_resource"](fork), driver["ROM"], "RomU")
output.with_name("Voodoo5.rom").write_bytes(rom)
output.with_name("Voodoo5.ndrv").write_bytes(driver["ndrv"](rom))
output.write_bytes(plistlib.dumps(archive, fmt=plistlib.FMT_BINARY))
