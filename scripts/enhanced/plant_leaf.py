"""The broad-leaf plant's picture, from the chosen drawing: half a leaf laid flat, u from the rib to the rim,
v from the stem to the tip.    python scripts/enhanced/plant_leaf.py SHEET.jpg"""
import sys

import numpy as np
from PIL import Image

im = np.asarray(Image.open(sys.argv[1]).convert("RGB").crop((0, 0, 1024, 1024)).resize((1600, 1600), Image.LANCZOS)).astype(float)
AT = [0, .12, .28, .42, .55, .68, .8, .9, 1]
RIB = [(431, 545), (444, 512), (465, 452), (489, 402), (516, 350), (548, 304), (580, 266), (606, 238), (648, 207)]
RIM = [(424, 520), (424, 462), (427, 412), (450, 345), (446, 312), (470, 276), (508, 238), (552, 214), (640, 206)]
H, W = 1024, 512
t = 1 - (np.arange(H) + .5) / H
u = (np.arange(W) + .5) / W * .95 - .03
p = [np.stack([np.interp(t, AT, [q[k] for q in e]) for k in (0, 1)], 1) for e in (RIB, RIM)]
q = (p[0][:, None] * (1 - u[None, :, None]) + p[1][:, None] * u[None, :, None]) * 2
x0, y0 = q[..., 0].astype(int), q[..., 1].astype(int)
fx, fy = (q[..., 0] - x0)[..., None], (q[..., 1] - y0)[..., None]
out = (im[y0, x0] * (1 - fx) + im[y0, x0 + 1] * fx) * (1 - fy) + (im[y0 + 1, x0] * (1 - fx) + im[y0 + 1, x0 + 1] * fx) * fy
# the drawing's stem end is in shade (the level has its own), and its light rim
row = out.mean((1, 2), keepdims=True)
out *= 1 + .75 * (np.clip(row.mean() / np.maximum(row, 1), .7, 1.8) - 1)
rim = np.clip((np.arange(W) / W - .965) / .02, 0, 1)[None, :, None]
out = out * (1 - rim * .6) + np.array([128, 168, 104.]) * rim * .6
# (the level tints it blue-green)
out *= np.array([1.32, 1.15, .78])
Image.fromarray(np.clip(out, 0, 255).astype("u1")).save("custom_assets/jak1/textures/vil1_plantleaf.jpg", quality=93)
