#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Integration test. Supply the owner's unmodified Voodoo 5 Macintosh CD."""
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def main(cd):
    tool = Path(__file__).resolve().parents[1] / "tools" / "extract-3dfx-driver.py"
    with tempfile.TemporaryDirectory() as name:
        base = Path(name)
        out = base / "driver"

        def run(image, dest, success):
            result = subprocess.run([sys.executable, str(tool), str(image), str(dest)],
                                    capture_output=True, text=True)
            if (result.returncode == 0) != success:
                raise AssertionError("unexpected extractor result: " + result.stderr)

        wrong = base / "wrong.toast"
        wrong.write_bytes(b"invalid test image")
        run(wrong, out, False)
        assert not out.exists()
        run(cd, out, True)
        snapshot = {p.name: p.read_bytes() for p in out.iterdir()}
        assert len(snapshot) == 20
        assert hashlib.sha256(snapshot["Voodoo5.ndrv"]).hexdigest() == (
            "e995ce98f90a6a089a38fd3a93895493ae1995d53fae2c4df949dc7bfe1e977b")
        assert len(snapshot["Voodoo5.rom"]) == 65536
        for info in out.glob("*.info"):
            data = json.loads(info.read_bytes())
            raw = bytes.fromhex(data["finder_info_hex"])
            assert len(raw) == 32 and data["name"] == info.stem
            assert raw[:4].decode("mac_roman") == data["type"]
            assert raw[4:8].decode("mac_roman") == data["creator"]
            assert int.from_bytes(raw[8:10], "big") == data["flags"]
            assert snapshot[info.stem + ".rsrc"] and snapshot[info.stem + ".data"]
        run(cd, out, True)
        assert {p.name: p.read_bytes() for p in out.iterdir()} == snapshot
        marker = out / "Voodoo5.ndrv"
        marker.write_bytes(b"existing output")
        run(cd, out, False)
        assert marker.read_bytes() == b"existing output"
    print("extract: approved media, forks, Finder info, repeat and refusal cases passed")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
