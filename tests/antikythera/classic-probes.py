#!/usr/bin/env python3
"""Generate local browser probes for IE 5 Mac / Safari 2. No external assets."""
from pathlib import Path
import struct, sys, zlib

root = Path(sys.argv[1])
root.mkdir(parents=True, exist_ok=True)
def chunk(tag, data):
    body = tag + data
    return struct.pack('>I',len(data)) + body + struct.pack('>I',zlib.crc32(body))
rgba = bytes.fromhex('ff000000 ff000080 ff0000ff')
png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR',struct.pack('>IIBBBBB',3,1,8,6,0,0,0)) + chunk(b'IDAT',zlib.compress(b'\x00'+rgba)) + chunk(b'IEND',b'')
(root/'alpha.png').write_bytes(png)
links = []
def page(name, instruction, body, *, label='utf-8', codec='utf-8'):
    text = ('<!DOCTYPE HTML PUBLIC "-//W3C//DTD HTML 4.01//EN" "http://www.w3.org/TR/html4/strict.dtd">'
            '<html><head><meta http-equiv="Content-Type" content="text/html; charset='+label+'">'
            '<title>'+name+'</title></head><body><h2>'+name+'</h2><p>'+instruction+'</p>'+body+
            '<p><a href="index.html">Index</a></p></body></html>')
    (root/(name+'.html')).write_bytes(text.encode(codec,errors='xmlcharrefreplace'))
    links.append('<li><a href="'+name+'.html">'+name+'</a></li>')
page('position','The green square covers the black outline entirely.',
     '<div style="position:relative;width:90px;height:70px;"><div style="position:absolute;left:20px;top:15px;width:30px;height:25px;border:1px solid black"></div>'
     '<div style="position:absolute;left:20px;top:15px;width:32px;height:27px;background:green"></div></div>')
page('fixed','Scroll to END. The green TOP marker stays at the top right.',
     '<div style="position:fixed;right:0;top:0;background:green;color:white">TOP</div><div style="height:1500px">START</div>END')
page('overflow','Scroll the inner box to INNER END, then the outer box to OUTER END. The red line stays outside both.',
     '<div style="width:180px;height:80px;overflow:auto;border:1px solid"><div style="width:130px;height:50px;overflow:auto;border:1px solid">'
     '<div style="height:120px">INNER START</div>INNER END</div><div style="height:120px">OUTER START</div>OUTER END</div><p style="color:red">OUTSIDE</p>')
page('controls','Type PORT in the field, then click Send. The address ends with word=PORT.',
     '<form action="controls.html" method="get"><div style="position:relative;left:18px;width:270px;height:44px">'
     '<input type="text" name="word" style="position:absolute;left:12px;top:4px"><input type="submit" value="Send" style="position:absolute;left:180px;top:4px"></div></form>')
page('alpha','The three color bands over blue should be blue, purple and red, left to right.',
     '<div style="background:#00f;width:120px;height:40px"><img alt="test PNG" src="alpha.png" width="120" height="40"></div>')
page('layers','Both links overlap. Clicking their center must open the green TARGET.',
     '<div style="position:relative;height:52px"><a style="position:absolute;left:12px;top:4px;width:100px;height:32px;z-index:0" href="wrong.html">Lower</a>'
     '<a style="position:absolute;left:12px;top:4px;width:100px;height:32px;background:#eee;z-index:1" href="target.html">Upper</a></div>')
page('target','GREEN TARGET','<b style="color:green">Correct link.</b>')
page('wrong','RED TARGET','<b style="color:red">Wrong link.</b>')
for name,label,codec,word in [('roman','macintosh','mac_roman','café'),('cyrillic','x-mac-cyrillic','mac_cyrillic','Парус')]:
    page(name,'Copy the word below and submit it. Record the address and displayed text. The ship and circle are numeric references.',
         '<p>'+word+' 船 ⛵</p><form action="'+name+'.html" method="get" accept-charset="UTF-8"><input name="word" value="'+word+'"><input type="submit" value="Send"></form>',
         label=label,codec=codec)
page('index','Record browser, OS version, font setup, viewport, result and a screenshot for each probe.', '<ol>'+''.join(links)+'</ol>')
