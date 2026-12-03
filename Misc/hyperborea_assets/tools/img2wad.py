#!/usr/bin/env python3
"""img2wad.py out.wad size name=image.png ... : textures to a Quake WAD2 (miptex, 4 mips), each
resized to size x size and dithered to the Quake palette without its fullbright colours."""
import sys, struct, numpy as np
from PIL import Image
out, size = sys.argv[1], int(sys.argv[2])
pal = np.frombuffer(open(__import__('os').path.join(__import__('os').path.dirname(__import__('os').path.abspath(__file__)), 'palette.lmp'), 'rb').read(), dtype=np.uint8).reshape(256, 3)
palimg = Image.new('P', (1, 1)); flat = list(pal[:224].flatten()) + list(pal[0].flatten()) * 32; palimg.putpalette(flat)
lumps = []
for arg in sys.argv[3:]:
    name, path = arg.split('=')
    im = Image.open(path).convert('RGB').resize((size, size), Image.LANCZOS)
    mips = []
    for k in range(4):
        s = size >> k
        q = im.resize((s, s), Image.LANCZOS).quantize(palette=palimg, dither=Image.Dither.FLOYDSTEINBERG)
        a = np.frombuffer(q.tobytes(), dtype=np.uint8).copy(); a[a >= 224] = 0
        mips.append(a.tobytes())
    hdr = struct.pack('<16sII', name.encode()[:15], size, size)
    off = 40; offs = []
    for m in mips: offs.append(off); off += len(m)
    lumps.append((name, hdr + struct.pack('<4I', *offs) + b''.join(mips)))
data = b''; dirs = b''; pos = 12
for name, blob in lumps:
    dirs += struct.pack('<iiibbh16s', pos, len(blob), len(blob), 0x44, 0, 0, name.encode()[:15])
    data += blob; pos += len(blob)
open(out, 'wb').write(b'WAD2' + struct.pack('<ii', len(lumps), pos) + data + dirs)
print(out, len(lumps), 'textures')
