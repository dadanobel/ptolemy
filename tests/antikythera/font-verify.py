#!/usr/bin/env python3
"""Verify an emitted sfnt without using the producer or CoreText."""
from pathlib import Path
from struct import unpack_from
import subprocess
import sys

def u16(b,p): return unpack_from('>H', b, p)[0]
def u32(b,p): return unpack_from('>I', b, p)[0]
def checksum(b):
    return sum(int.from_bytes((b+bytes(-len(b)%4))[i:i+4],'big') for i in range(0,len(b),4)) & 0xffffffff
def read(b):
    assert checksum(b) == 0xb1b0afba
    out={}
    for i in range(u16(b,4)):
        tag,crc,off,n=unpack_from('>4sIII',b,12+16*i)
        assert off%4==0 and off+n<=len(b) and tag not in out
        v=b[off:off+n]
        assert checksum(v[:8]+bytes(4)+v[12:] if tag==b'head' else v)==crc
        out[tag]=v
    return out
def glyphs(t):
    assert u16(t[b'head'],50)==1
    offsets = [u32(t[b'loca'],i*4) for i in range(1+u16(t[b'maxp'],4))]
    return [t[b'glyf'][a:b] for a,b in zip(offsets,offsets[1:])]
def map4(cmap):
    off=u32(cmap,8); t=cmap[off:]
    assert u16(t,0)==4 and u16(t,2)==len(t)
    k=u16(t,6)//2
    output={}
    for i in range(k):
        a=u16(t,16+2*k+2*i); b=u16(t,14+2*i); d=u16(t,16+4*k+2*i)
        assert u16(t,16+6*k+2*i)==0
        for c in range(a,b+1):
            if c!=65535: output[c]=(c+d)&65535
    return output

def main():
    dest,tool=Path(sys.argv[1]),Path(sys.argv[2])
    selected=dest/'letters'
    selected.write_bytes(bytes.fromhex('0041 e000'))
    produced=[]
    for fmt in ('ttf','woff','woff2'):
        sf=dest/(fmt+'.out')
        subprocess.run([tool,dest/('sample.'+fmt),selected,sf],check=True)
        produced.append(sf.read_bytes())
    assert len(set(produced))==1
    t=read(produced[0]); original=read((dest/'sample.ttf').read_bytes())
    assert map4(t[b'cmap'])=={65:1,0xe000:3}
    g=glyphs(t); src=glyphs(original)
    assert g[1] and g[3] and g[1]==src[1] and g[3]==src[3] and not g[2] and not g[4]
    selected.write_bytes(bytes.fromhex('e000'))
    subprocess.run([tool,dest/'sample.woff2',selected,dest/'icon.ttf'],check=True)
    icon=read((dest/'icon.ttf').read_bytes())
    assert map4(icon[b'cmap'])=={0xe000:3} and glyphs(icon)[1]==src[1]
    for blocked in ('restricted.ttf','variable.ttf','color.ttf'):
        assert subprocess.run([tool,dest/blocked,selected,dest/'bad.ttf']).returncode==1, blocked
    wrong_size=bytearray((dest/'sample.woff').read_bytes())
    wrong_size[16:20]=(u32(wrong_size,16)+4).to_bytes(4,'big')
    for raw in (wrong_size,b'bad', (dest/'sample.woff').read_bytes()[:-1], (dest/'sample.woff2').read_bytes()[:-1]):
        (dest/'invalid').write_bytes(raw)
        assert subprocess.run([tool,dest/'invalid',selected,dest/'bad.ttf']).returncode==1
    print('PASS: TTF, WOFF and WOFF2 yield identical bytes, checksums, cmap and outlines; composite closure and rejection checks.')
if __name__=='__main__': main()
