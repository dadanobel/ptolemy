#!/usr/bin/env python3
"""An original five-glyph TrueType test face, with one composite private-use icon."""
from pathlib import Path
from struct import pack, pack_into
import subprocess
import sys
import zlib

def checksum(b):
    b += bytes(-len(b) % 4)
    return sum(int.from_bytes(b[i:i+4], 'big') for i in range(0,len(b),4)) & 0xffffffff

def u16s(*values):
    return b''.join(pack('>H', i & 65535) for i in values)

def glyph(points):
    xs,ys = zip(*points)
    dx = [xs[0]] + [b-a for a,b in zip(xs,xs[1:])]
    dy = [ys[0]] + [b-a for a,b in zip(ys,ys[1:])]
    b = u16s(1,min(xs),min(ys),max(xs),max(ys),len(xs)-1,0) + bytes([1])*len(xs) + u16s(*dx,*dy)
    return b + bytes(-len(b)%2)

def tables():
    g = glyph([(0,0),(500,0),(250,700)])
    square = glyph([(0,0),(400,0),(400,400),(0,400)])
    comp = u16s(-1,0,0,500,700,3,1,0,0)
    shapes = [b'',g,square,comp,square]
    offs=[0]
    for v in shapes: offs.append(offs[-1]+len(v))
    head = pack('>IIIIHHqqhhhhHHhhh',0x10000,0x10000,0,0x5f0f3cf5,3,1000,0,0,0,0,500,700,0,8,2,1,0)
    hhea = pack('>I',0x10000) + u16s(800,-200,0,650,0,0,500,1,0,0,0,0,0,0,0,5)
    maxp = pack('>I',0x10000)+u16s(5,4,1,4,1,2,0,0,0,0,0,0,1,1)
    os2 = bytearray(78)
    pack_into('>HhHH',os2,0,0,580,400,5)
    os2[58:62] = b'PTOL'
    os2[62:78] = u16s(0x40,65,0xe000,800,-200,0,800,200)
    cmap = u16s(0,1,3,1)+pack('>I',12)+u16s(4,48,0,8,8,2,0,65,66,0xe000,65535,0,
        65,66,0xe000,65535,1-65,2-66,3-0xe000,1,0,0,0,0)
    strings={1:'Ptolemy Fixture',2:'Regular',4:'Ptolemy Fixture Regular',6:'PtolemyFixture-Regular'}
    records=b''; buf=b''
    for id,text in strings.items():
        v=text.encode('utf-16-be')
        records+=u16s(3,1,0x409,id,len(v),len(buf));buf+=v
    return {'head':head,'hhea':hhea,'hmtx':u16s(500,0,600,0,650,0,600,0,640,0),
            'maxp':maxp,'OS/2':bytes(os2),'name':u16s(0,len(strings),6+12*len(strings))+records+buf,
            'post':pack('>I',0x30000)+bytes(28),'cmap':cmap,'loca':b''.join(pack('>I',i) for i in offs),
            'glyf':b''.join(shapes)}

def sfnt_and_woff(t):
    items=sorted(t.items()); n=len(items); power=1<<(n.bit_length()-1)
    head=pack('>IHHHH',65536,n,power*16,power.bit_length()-1,(n-power)*16)
    data=b''; directory=b''; start=12+16*n; h=0
    for k,b in items:
        if k=='head': h=start+len(data)
        directory+=pack('>4sIII',k.encode(),checksum(b),start+len(data),len(b))
        data+=b+bytes(-len(b)%4)
    out=bytearray(head+directory+data)
    fix=(0xb1b0afba-checksum(bytes(out)))&0xffffffff
    pack_into('>I',out,h+8,fix)
    t={**t,'head':bytes(out[h:h+54])}
    start=44+20*n;data=b'';directory=b''
    for k,b in sorted(t.items()):
        c=zlib.compress(b); c=c if len(c)<len(b) else b
        crc=checksum(b[:8]+bytes(4)+b[12:]) if k=='head' else checksum(b)
        directory+=pack('>4sIIII',k.encode(),start+len(data),len(c),len(b),crc)
        data+=c+bytes(-len(c)%4)
    head=pack('>4sIIHHIHHIIIII',b'wOFF',65536,start+len(data),n,0,len(out),1,0,0,0,0,0,0)
    return bytes(out),head+directory+data,t

def transformed_fixture():
    # WOFF2 5.1: one contour per simple glyph, one component for the private-use icon.
    flag,coords=bytearray(),bytearray()
    triangle=[(0,0),(500,0),(250,700)]
    square=[(0,0),(400,0),(400,400),(0,400)]
    for points in (triangle,square,square):
        x=y=0
        for px,py in points:
            dx,dy=px-x,py-y; x,y=px,py
            flag.append(124+(dx>=0)+2*(dy>=0))
            coords+=u16s(abs(dx),abs(dy))
        coords.append(0)  # instruction length
    streams=[u16s(0,1,1,65535,1),bytes([3,4,4]),flag,coords,
             u16s(3,1,0,0),bytes([16,0,0,0])+u16s(0,0,500,700),b'']
    return u16s(0,0,5,1)+b''.join(pack('>I',len(v)) for v in streams)+b''.join(streams)

def make_woff2(t,total,transform=False):
    def base128(v):
        digits=[v&127];v>>=7
        while v: digits.append(128|(v&127));v>>=7
        return bytes(reversed(digits))
    known=['cmap','head','hhea','hmtx','maxp','name','OS/2','post','cvt ','fpgm','glyf','loca','prep']
    directory=b'';data=b''
    for k,b in sorted(t.items()):
        flag=known.index(k) | (192 if k in ('glyf','loca') and not transform else 0)
        directory+=bytes([flag])+base128(len(b))
        if transform and k in ('glyf','loca'):
            b=transformed_fixture() if k=='glyf' else b''
            directory+=base128(len(b))
        data+=b
    brotli=subprocess.run(['node','-e',"const z=require('node:zlib'),f=require('node:fs');process.stdout.write(z.brotliCompressSync(f.readFileSync(0)))"],input=data,stdout=subprocess.PIPE,check=True).stdout
    payload=directory+brotli
    payload+=bytes(-len(payload)%4)
    size=48+len(payload)
    head=pack('>4sIIHHIIHHIIIII',b'wOF2',65536,size,len(t),0,total,len(brotli),1,0,0,0,0,0,0)
    return head+payload

if __name__=='__main__':
    dest=Path(sys.argv[1])
    orig=tables()
    t,w,tables2=sfnt_and_woff(orig)
    (dest/'sample.ttf').write_bytes(t)
    (dest/'sample.woff').write_bytes(w)
    (dest/'sample.woff2').write_bytes(make_woff2(tables2,len(t)))
    (dest/'transformed.woff2').write_bytes(make_woff2(tables2,len(t),True))
    restricted=bytearray(orig['OS/2']);pack_into('>H',restricted,8,0x100)
    variable=pack('>IHHHHHH',0x10000,16,2,1,20,0,8)+pack('>4siiiHH',b'wght',100<<16,400<<16,900<<16,0,256)
    (dest/'variable.ttf').write_bytes(sfnt_and_woff({**orig,'fvar':variable})[0])
    (dest/'color.ttf').write_bytes(sfnt_and_woff({**orig,'COLR':pack('>HHIIH',0,0,14,14,0)})[0])
    (dest/'restricted.ttf').write_bytes(sfnt_and_woff({**orig,'OS/2':restricted})[0])
