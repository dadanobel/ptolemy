#!/usr/bin/env python3
"""Compile the boundary tests and verify that removing individual checks breaks them."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
cc = os.environ.get("CC", "clang")
flags = ["-std=gnu11", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror", "-g", "-fsanitize=address,undefined"]
cases = {
    "egress": ("src/antikythera/egress.m", "tests/antikythera/egress.m", [
        ("shared IPv4", "!(a == 100 && b >= 64 && b < 128)", "true"),
        ("attached subnet", "if (valid && !diff)", "if (valid && diff == 257)"),
        ("public IPv6 boundary", "b[1] == 0xff && b[2] < 0x10", "b[1] == 0xff"),
        ("local suffix", '".local",', '".unused",'),
    ]),
    "forms": ("src/web.c", "tests/antikythera/forms.c", [
        ("ambiguous framing", ' || pt_web_header(q,"Transfer-Encoding")', ""),
        ("duplicate headers", "++seen>1", "++seen>2"),
        ("empty body", " || !size) return 0;", ") return 0;"),
        ("charset", 'if (strcasecmp(ct,"charset=utf-8")', 'if (0 && strcasecmp(ct,"charset=utf-8")'),
    ])
}

with tempfile.TemporaryDirectory() as folder:
    work = Path(folder)
    (work / "src/antikythera").mkdir(parents=True)
    shutil.copy(root / "src/antikythera/egress.h", work / "src/antikythera")
    for group, (src, test, changes) in cases.items():
        for item in (src, test):
            (work / item).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(root / item, work / item)
        original = (root / src).read_text()
        for name, a, b in [("baseline", "", ""), *changes]:
            if a and original.count(a) != 1:
                raise SystemExit(f"Mutation drift: {name}")
            (work / src).write_text(original.replace(a, b) if a else original)
            link = (["-fobjc-arc", "-framework", "Foundation", "-framework", "Network"] if group == "egress" else
                    [str(work / src), "-I", str(root / "include")])
            exe = work / group
            subprocess.run([cc, *flags, str(work / test), *link, "-o", str(exe)], check=True)
            run = subprocess.run([exe], cwd=work, capture_output=True)
            if (run.returncode == 0) != (name == "baseline"):
                raise SystemExit(f"{group} {name}: unexpected status {run.returncode}")
            print(group, "PASS" if not a else "caught", name)
    exe = work / "typed-forms"
    subprocess.run([cc, *flags, "-fobjc-arc", "-I", str(root / "include"), str(root / "tests/antikythera/typed-forms.m"),
                    str(root / "src/web.c"), "-framework", "Foundation", "-o", str(exe)], check=True)
    subprocess.run([exe], check=True)
