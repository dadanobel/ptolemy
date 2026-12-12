#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check stable frame baselines separately from the outstanding 2x2 texture finding."""

import csv
import sys
from pathlib import Path


def read(path):
    with path.open() as f:
        return list(csv.DictReader(f, delimiter="\t"))


def main(path):
    fixed = {
        "green": "b092300f856e1afce906c03be9d9b92023188296041e1a0239a84c992dd4ee60",
        "red": "f5b5a0d6ed77be27593b6294b87af9457455f2e6fc7148687cb43405d5718d2a",
        "quad4": "c2564e87ea3d0a3e41b9b09b218181ba58afedb9fb6a9f5e6c448e5e52564103",
    }
    for version in ("glide2", "glide3"):
        if (path / (version + "-status.txt")).read_text().strip() not in ("frame mismatch", "pass"):
            raise SystemExit(version + ": run incomplete or device rejected accesses")
        rows = read(path / (version + "-frames.tsv"))
        if len(rows) != 4 or len(set(row["frame"] for row in rows)) != 4:
            raise SystemExit("incomplete frames")
        frames = {row["frame"]: row for row in rows}
        for tag, sha in fixed.items():
            row = frames[version + "-" + tag]
            if (row["pixels"], row["different"], row["actual_rgba_sha256"], row["expected_rgba_sha256"]) != (
                "307200",
                "0",
                sha,
                sha,
            ):
                raise SystemExit(f"{version}/{tag}: regression")
        print(version + ": 3 full-frame controls match")
        row = frames[version + "-quad2"]
        if row["expected_rgba_sha256"] != "be571c442720d5ee8860518ae1324f9a998cae2016f73b98bab5fc23fda0d2b0":
            raise SystemExit(version + ": 2x2 analytic fixture changed")
        packets = read(path / (version + "-packets.tsv"))
        for tag, wanted in [("quad2", "f800001f"), ("quad4", "001ff800")]:
            first = next((p for p in packets if p["frame"] == tag and p["space"] == "0"), None)
            if first is None or first["payload_words"].split()[0] != wanted:
                raise SystemExit(f"{version}/{tag}: driver transfer changed")
        if (
            row["different"] == "32640"
            and row["actual_rgba_sha256"] == "2478eeca3d7647118d3d861efbd9acb6eece21f43601b0a2e793681b2fcfbc4e"
        ):
            print(version + ": OPEN 2x2 color mismatch reproduced (32640/307200)")
        elif row["different"] == "0" and row["actual_rgba_sha256"] == row["expected_rgba_sha256"]:
            print(version + ": 2x2 currently matches; review against the recorded transfer")
        else:
            raise SystemExit(version + ": changed 2x2 result; inspect actual/expected images")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
