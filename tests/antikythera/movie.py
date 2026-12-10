#!/usr/bin/env python3
"""Build sample streams from scratch and read the muxer's tables independently."""
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

def u32(*n):
    return struct.pack(">" + "I" * len(n), *n)

def atom(name, payload):
    return u32(8 + len(payload)) + name.encode("ascii") + payload

def full(name, flags, payload):
    return atom(name, u32(flags) + payload)

def exp(n):
    b = format(n + 1, "b")
    return "0" * (len(b) - 1) + b

def bits(text, trailing=False):
    text += "1" if trailing else ""
    text += "0" * (-len(text) % 8)
    return bytes(int(text[i:i+8], 2) for i in range(0, len(text), 8))

def nal(header, rbsp):
    data = bytearray([header])
    run = 0
    for b in rbsp:
        if run == 2 and b <= 3:
            data.append(3)
            run = 0
        data.append(b)
        run = run + 1 if b == 0 else 0
    return bytes(data)

# Complete tiny H.264 Baseline sequence: each picture is an intra PCM macroblock.
# Timing info declares exactly 10 frames/sec. Every picture can start a segment.
SPS = nal(0x67, bytes([66, 0xc0, 30]) + bits(exp(0) + exp(0) + exp(2) + exp(1) + "0" +
    exp(0) + exp(0) + "1101" + "00001" + format(1, "032b") + format(20, "032b") + "10000", True))
PPS = nal(0x68, bits(exp(0) + exp(0) + "00" + exp(0) * 3 + "000" + exp(0)*3 + "000", True))
AVCC = bytes([1, 66, 0xc0, 30, 255, 225]) + struct.pack(">H", len(SPS)) + SPS + bytes([1]) + struct.pack(">H",len(PPS)) + PPS

def pcm_nal(i):
    header = exp(0) + exp(2) + exp(0) + "0000" + exp(i) + "00" + exp(0) + exp(25)
    macro = bytes([32 + 12*i]) * 256 + bytes([120,] * 64 + [150,] * 64)
    return nal(0x65, bits(header) + macro + bytes([128]))

VIDEOS = [u32(len(n)) + n for i in range(4) for n in [pcm_nal(i)]]
# One silent LC AAC mono SCE: no scale-factor bands, no tools; END then alignment.
AUDIO = bits("000" + "0000" + "01100100" + "0000" + "000000" + "0" + "000" + "111")
AUDIOS = [AUDIO] * 16
ASC = bytes.fromhex("1208")  # 44100 Hz, mono, AAC LC.
ESDS = bytes.fromhex("03190001000411401500000000000000000000000502") + ASC + bytes.fromhex("060102")

def track(id, audio=False):
    rate = 44100 if audio else 90000
    if audio:
        fields = bytes(6) + b'\0\1' + bytes(8) + struct.pack(">HHII",1,16,0,rate<<16)
        sample = atom("mp4a", fields + full("esds",0,ESDS))
    else:
        fields = bytearray(78)
        struct.pack_into(">H",fields,6,1)
        struct.pack_into(">HH",fields,24,16,16)
        sample = atom("avc1", bytes(fields) + atom("avcC", AVCC))
    desc = full("stsd",0,u32(1)+sample)
    data_ref = atom("dinf",full("dref",0,u32(1)+full("url ",1,b"")))
    empty = full("stts",0,u32(0))+full("stsc",0,u32(0))+full("stsz",0,u32(0,0))+full("stco",0,u32(0))
    mh = full("smhd",0,bytes(4)) if audio else full("vmhd",1,bytes(8))
    minf = atom("minf", mh + data_ref + atom("stbl",desc+empty))
    mdhd = full("mdhd",0,u32(0,0,rate,0,0))
    hdlr = full("hdlr",0,u32(0)+(b"soun" if audio else b"vide")+bytes(13))
    matrix = u32(65536,0,0,0,65536,0,0,0,1<<30)
    tk = u32(0,0,id,0,0)+bytes(12)+struct.pack(">HH",256 if audio else 0,0)+matrix+u32(0 if audio else 16<<16,0 if audio else 16<<16)
    return atom("trak",full("tkhd",7,tk) + atom("mdia",mdhd+hdlr+minf))

def init():
    ext = b''.join(full("trex",0,u32(i,1,d,0,0)) for i,d in [(1,9000),(2,1024)])
    return atom("ftyp",b"isom"+u32(0)+b"isom") + atom("moov",full("mvhd",0,u32(0,0,1000,0,65536)+struct.pack(">H",256)+bytes(10)+u32(65536,0,0,0,65536,0,0,0,1<<30)+bytes(24)+u32(3))+track(1)+track(2,True)+atom("mvex",ext))

def fragment(no, v, a, *, stamp=None, extra=b"", offset_delta=0):
    def traf(id, samples, data_at):
        tfhd = full("tfhd",0x20000,u32(id))
        t = (no - 1) * (18000 if id==1 else 8192)
        if stamp is not None and id==1: t = stamp
        tfdt = full("tfdt",1 << 24,struct.pack(">Q", t))
        trun = full("trun",0x201,u32(len(samples),data_at & 0xffffffff)+u32(*map(len,samples)))
        return atom("traf",tfhd+tfdt+trun+extra)
    def moof(base):
        return atom("moof",full("mfhd",0,u32(no))+traf(1,v,base+offset_delta)+traf(2,a,base+sum(map(len,v))))
    first = len(moof(0))+8
    return moof(first) + atom("mdat", b''.join(v+a))

def psi(table_id, data):
    body = bytes([table_id]) + struct.pack(">H",0xb000 | (len(data)+4)) + data
    crc = 0xffffffff
    for b in body:
        crc ^= b<<24
        for _ in range(8):
            crc = ((crc << 1) ^ (0x04c11db7 if crc & 0x80000000 else 0)) & 0xffffffff
    return b"\0"+body+u32(crc)

def tsclip():
    pat=psi(0, bytes.fromhex("0001c100000001e100"))
    pmt=psi(2, bytes.fromhex("0001c10000e101f0001be101f0000fe102f000"))
    def psi_packet(pid,data):
        return bytes([0x47, 0x40 | (pid>>8),pid&255,0x10])+data+b"\xff"*(184-len(data))
    packets=[psi_packet(0,pat),psi_packet(256,pmt)]
    counters={}
    def pes(pid, stream, pts, data):
        time=bytes([0x21 | ((pts>>29)&14),(pts>>22)&255,1|((pts>>14)&254),(pts>>7)&255,1|((pts<<1)&254)])
        packet=b'\0\0\1'+bytes([stream])+struct.pack(">H",8+len(data))+b'\x80\x80\x05'+time+data
        while packet:
            piece, packet = packet[:184],packet[184:]
            start = len(piece)>3 and piece[:4]==b'\0\0\1'+bytes([stream])
            tail=184-len(piece)
            adaptation=bytes([tail-1])+bytes(tail-1) if tail else b""
            c=counters.get(pid,0); counters[pid]=(c+1)%16
            packets.append(bytes([0x47, (64 if start else 0) | (pid>>8),pid&255, (0x30 if tail else 0x10)|c])+adaptation+piece)
    for group in range(4):
        nals = ([SPS,PPS] if not group else [])+[pcm_nal(group)]
        pes(257,0xe0,((1<<33)-11000+9000*group) % (1<<33),b"".join(b"\0\0\0\1"+n for n in nals))
        length=7+len(AUDIO)
        adts=bytes([255,0xf1,0x50,0x40|(length>>11),(length>>3)&255,0x1f|((length&7)<<5),0xfc])
        pes(258,0xc0,((1<<33)-11000+(90000*1024*4*group)//44100) % (1<<33),(adts+AUDIO)*4)
    return b"".join(packets)


def clip():
    return init()+fragment(1,VIDEOS[:2],AUDIOS[:8])+fragment(2,VIDEOS[2:],AUDIOS[8:])

def atoms(data):
    pos = 0
    while pos < len(data):
        size, typ = struct.unpack_from(">I4s", data, pos)
        assert size >= 8 and pos+size <= len(data)
        yield typ.decode(), data[pos+8:pos+size]
        pos += size

def child(data, typ):
    found = [b for t,b in atoms(data) if t == typ]
    assert len(found)==1, typ
    return found[0]

def words(data):
    assert len(data)%4 == 0
    return struct.unpack(">"+"I"*(len(data)//4),data)

def verify(movie):
    assert [t for t,_ in atoms(movie)] == ["ftyp","moov","mdat"]
    moov = child(movie,"moov")
    assert words(child(moov,"mvhd")[:20])[-2:] == (1000,400)
    tracks = [b for t,b in atoms(moov) if t=="trak"]
    assert len(tracks)==2
    for t,expected,dur in zip(tracks,[VIDEOS,AUDIOS],[9000,1024]):
        mdia = child(t,"mdia")
        assert words(child(mdia,"mdhd")[:20])[-1] == len(expected)*dur
        stbl = child(child(mdia,"minf"),"stbl")
        stsd = child(stbl,"stsd")
        assert (AVCC if expected is VIDEOS else ASC) in stsd
        assert words(child(stbl,"stts")) == (0,1,len(expected),dur)
        assert words(child(stbl,"stsc")) == (0,1,1,1,1)
        sizes = words(child(stbl,"stsz"))
        assert sizes[:3] == (0,0,len(expected))
        offsets = words(child(stbl,"stco"))
        assert offsets[:2] == (0,len(expected)) and list(offsets[2:])==sorted(offsets[2:])
        if expected is VIDEOS:
            assert words(child(stbl,"stss")) == (0,len(expected),*range(1,len(expected)+1))
        for off,size,source in zip(offsets[2:],sizes[3:],expected):
            assert movie[off:off+size] == source
    assert len(child(movie,"mdat")) == sum(map(len,VIDEOS+AUDIOS))

def main():
    with tempfile.TemporaryDirectory() as name:
        temp = Path(name)
        exe = temp/"pack"
        src = ROOT/"src/antikythera/qt_movie.c"
        subprocess.run(["cc","-std=c11","-O1","-Wall","-Wextra","-Werror","-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all",src,ROOT/"tools/antikythera-mp4.c","-o",exe],check=True)
        raw=temp/"input"; out=temp/"result.mp4"
        raw.write_bytes(clip())
        subprocess.run([exe,raw,out],check=True)
        verify(out.read_bytes())
        keep=out.read_bytes()
        assert subprocess.run([exe,raw,out],capture_output=True).returncode and out.read_bytes()==keep
        if len(sys.argv)>1: Path(sys.argv[1]).write_bytes(keep)
        out.unlink()
        def reject(b,reason):
            raw.write_bytes(b)
            got=subprocess.run([exe,raw,out],capture_output=True)
            assert got.returncode==1 and reason.encode() in got.stderr and not out.exists(), got.stderr
        raw.write_bytes(tsclip())
        subprocess.run([exe,raw,out],check=True)
        verify(out.read_bytes())
        assert out.read_bytes() == keep, "TS and fragmented inputs represent exactly the same movie"
        out.unlink()
        damaged = bytearray(tsclip()); damaged[13] ^= 1
        reject(damaged,"CRC")
        damaged = bytearray(tsclip()); damaged[188*3+3] ^= 1
        reject(damaged,"continuity")
        reject(tsclip()[:-1],"partial TS")
        reject(clip()[:-1],"media data")
        reject(init()+fragment(1,VIDEOS[:2],AUDIOS[:8],offset_delta=-10),"outside")
        reject(init()+fragment(1,VIDEOS[:2],AUDIOS[:8])+fragment(2,VIDEOS[2:],AUDIOS[8:],stamp=17000),"timeline")
        reject(init()+fragment(1,VIDEOS[:2],AUDIOS[:8],extra=atom("senc",bytes(12))),"metadata")
        reject(clip().replace(b"url "+u32(1),b"url "+u32(0)),"external")
        reject(clip().replace(AVCC,AVCC[:1]+bytes([100])+AVCC[2:]),"Baseline")
        reject(clip().replace(ESDS,ESDS.replace(ASC,bytes([0xf8,0x08]))),"AAC-LC")
        print("PASS: front moov, timestamps, both tracks' sample tables and identical 4 AVC/16 AAC packets; identical output from MPEG-TS including timestamp wrap, 10 rejections, overwrite protection")

if __name__=="__main__":
    main()
