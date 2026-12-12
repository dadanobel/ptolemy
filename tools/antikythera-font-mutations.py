#!/usr/bin/env python3
"""Check that the font fixture catches concrete regressions in subset policy and geometry."""
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=root/'src/antikythera/font.c'
tests=root/'tests/antikythera'
mutations=[
    ('composite dependency','!keep(g, u16(g->glyf + at + 2), depth + 1)','depth == 999'),
    ('discarded glyph','g.state[i] != 2', 'g.state[i] == 9'),
    ('embedding policy','(u16(t[OS2].p + 8) != 0 && u16(t[OS2].p + 8) != 8)', '0'),
    ('file checksum','0xb1b0afba - sum32(out, total)','0xb1b0afbb - sum32(out, total)'),
    ('colour table','"COLR", "CPAL"', '"zzzz","CPAL"'),
    ('variation table','"fvar"', '"zzzz"'),
    ('directory size','sfnt_size == u32(in + 16)', '1'),
]
with tempfile.TemporaryDirectory() as tmp:
    tmp=Path(tmp)
    subprocess.run(['python3',tests/'font-fixture.py',tmp],check=True)
    original=src.read_text()
    for label,old,new in mutations:
        assert original.count(old)==1
        changed=tmp/'font.c'; changed.write_text(original.replace(old,new))
        exe=tmp/'subset'
        subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(src.parent),
                        changed,tests/'font-tool.c','-framework','CoreText','-framework','CoreGraphics','-framework','CoreFoundation','-o',exe],check=True)
        child=subprocess.run(['python3',tests/'font-verify.py',tmp,exe],capture_output=True)
        if child.returncode==0 or b'AssertionError' not in child.stderr:
            raise RuntimeError(f'{label}: unexpected test outcome: {child.stderr.decode()}')
        print('caught',label)
