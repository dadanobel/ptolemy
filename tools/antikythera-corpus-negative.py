#!/usr/bin/env python3
"""Corrupt isolated copies of the bridge/test tree; each named failure must be detected."""
from pathlib import Path
from tempfile import TemporaryDirectory
import platform, shutil, subprocess

root=Path(__file__).resolve().parent.parent
def execute(command, cwd):
    return subprocess.run(command,cwd=cwd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
def change(path, needle, replacement):
    s=path.read_text()
    if s.count(needle)!=1: raise AssertionError('mutation anchor: '+str(path))
    path.write_text(s.replace(needle,replacement))

with TemporaryDirectory() as tmp:
    tree=Path(tmp)
    for name in ('src/antikythera','tests/antikythera/corpus'):
        shutil.copytree(root/name,tree/name)
    (tree/'tools').mkdir()
    for name in ('antikythera-test.js','antikythera-corpus.js'):
        shutil.copy2(root/'tools'/name,tree/'tools'/name)
    for fixture,anchor,mutation,message in [
        ('docs-en-2-grid','if (scrolls)\n                    mine.unshift','if (false)\n                    mine.unshift','expectation failure'),
        ('map-en-2-grid','if (profile !== -1 || decor.length','if (true || decor.length','missing native decoration PNG'),
        ('map-en-2-grid',"brush.addColorStop(1,grad[3]);","brush.addColorStop(1,grad[2]);",'incorrect gradient strip')]:
        mirror=tree/'src/antikythera/mirror.js'
        shutil.copy2(root/'src/antikythera/mirror.js',mirror)
        change(mirror,anchor,mutation)
        r=execute(['node',str(tree/'tools/antikythera-test.js'),'--corpus','--case',fixture,'--out',str(tree/'out')],tree)
        if r.returncode==0 or message not in r.stdout: raise AssertionError(r.stdout)
        print('PASS rejected:',message)
    if platform.system()=='Darwin':
        shutil.copy2(root/'tests/antikythera-charset.m',tree/'tests/antikythera-charset.m')
        for anchor,bad in [('kCFStringEncodingMacCyrillic : kCFStringEncodingMacRoman','kCFStringEncodingMacRoman : kCFStringEncodingMacRoman'),
                           ('|| [s containsString:@"name=\\"n"]','|| NO'),
                           ('scalar = CFStringGetLongCharacterForSurrogatePair','scalar = 1 + CFStringGetLongCharacterForSurrogatePair')]:
            header=tree/'src/antikythera/charset.h'
            shutil.copy2(root/'src/antikythera/charset.h',header)
            change(header,anchor,bad)
            cc=execute(['clang','-fobjc-arc','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','tests/antikythera-charset.m','-framework','Foundation','-framework','CoreFoundation','-o','probe'],tree)
            if cc.returncode: raise AssertionError(cc.stdout)
            r=execute([str(tree/'probe')],tree)
            if r.returncode==0 or 'Assertion failed' not in r.stdout: raise AssertionError(r.stdout)
            print('PASS rejected:',anchor)
