#!/usr/bin/env python3
"""festive repaint -> overlay lmp (w, h, indices; 255 = keep the player's own pixel) + preview
usage: overlay.py orig_skin.png festive.png palette.lmp out.lmp preview.png"""
import sys, struct
import numpy as np
from PIL import Image, ImageFilter
from hatlib import palette, quantize_img
o_png, f_png, palp, out, prev = sys.argv[1:6]
pal = palette(palp)
orig = Image.open(o_png).convert('RGB'); w, h = orig.size
fest = Image.open(f_png).convert('RGB').resize((w, h), Image.LANCZOS)
A = np.asarray(orig, np.float32); B = np.asarray(fest, np.float32)
d = np.sqrt(((A - B) ** 2 * [0.3, 0.59, 0.11]).sum(2) * 3)
mask = d > 38
# clean: majority filter twice, then grow by one pixel so edges of painted parts are covered
m = Image.fromarray((mask * 255).astype(np.uint8))
for _ in range(2):
    m = m.filter(ImageFilter.ModeFilter(5))
m = m.filter(ImageFilter.MaxFilter(3))
mask = np.asarray(m) > 127
if len(sys.argv) > 6:  # the body-part map (elf.py's .labels): clothes are repainted whatever the difference
    lab = np.frombuffer(open(sys.argv[6], 'rb').read(), np.uint8).reshape(h, w)
    mask = mask | (lab > 0)
# never over the original's fullbright pixels (the muzzle flashes)
oq = np.frombuffer(bytes(quantize_img(orig, pal, allow_fb=True)), np.uint8).reshape(h, w)
mask &= oq < 224
q = np.frombuffer(bytes(quantize_img(fest, pal)), np.uint8).reshape(h, w).copy()
q[~mask] = 255
open(out, 'wb').write(struct.pack('<ii', w, h) + q.tobytes())
pv = np.asarray(orig).copy()
palarr = np.array(pal, np.uint8)
pv[mask] = palarr[q[mask]]
side = np.zeros((h, w, 3), np.uint8); side[mask] = palarr[q[mask]]
Image.fromarray(np.concatenate([pv, side], 1)).resize((w * 4, h * 2), Image.NEAREST).save(prev)
print(out, 'overlay pixels', int(mask.sum()), 'of', w * h)
