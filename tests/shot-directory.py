#!/usr/bin/env python3
"""Check the requested --shots directory before booting a guest."""
from pathlib import Path
import re
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1] / "src/firmware.c").read_text()
func = re.search(r"^static int prepare_shot_dir\([^\n]+?\{.*?^\}", src, re.M | re.S).group()
with tempfile.TemporaryDirectory() as t:
    root = Path(t)
    test = root/"test.c"
    test.write_text("#include <errno.h>\n#include <sys/stat.h>\n#include <unistd.h>\n"
                    + func + "\nint main(int argc, char **argv) { return argc != 2 || prepare_shot_dir(argv[1]) != 0; }\n")
    exe = root/"test"
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", str(test), "-o", str(exe)], check=True)
    out = root/"shots"
    for i in range(2):
        subprocess.run([str(exe), str(out)], check=True)
    content = out/"existing.ppm"
    content.write_bytes(b"keep")
    assert subprocess.run([str(exe), str(content)]).returncode and content.read_bytes()==b"keep"
    assert subprocess.run([str(exe), str(root/"absent"/"shots")]).returncode
    print("New and existing directories accepted; file and missing parent rejected before boot")
