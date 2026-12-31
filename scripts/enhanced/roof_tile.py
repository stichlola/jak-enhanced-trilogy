"""Sandover's roof tile picture, from the chosen drawing (wide shallow tiles with a ridge).

    python scripts/enhanced/roof_tile.py SHEET.jpg GAME_TILE.png

SHEET: the 2x2 sheet of 2048 px, its bottom right one. The picture is laid on sandover_roof.py's tile:
u across its two humps, v from its back to its front rim (0 to 0.88), then the rim's face."""
import sys

import numpy as np
from PIL import Image, ImageFilter

im = np.asarray(Image.open(sys.argv[1]).convert("RGB").crop((1024, 1024, 2048, 2048))).astype(float)
game = np.asarray(Image.open(sys.argv[2]).convert("RGB")).astype(float).mean((0, 1))
k, N = 1024 / 800, 512
# each hump of the front row, from its left valley (0) over its crest (1) to its right one (2): the front rim, the back
AT = [0, 0.1, 0.45, 0.72, 1, 1.33, 1.56, 1.87, 2]
HUMPS = [([(75, 478), (92, 475), (140, 442), (165, 434), (190, 430), (235, 437), (260, 445), (295, 465), (312, 465)],
          [(110, 318), (122, 316), (150, 299), (175, 287), (200, 282), (235, 288), (262, 299), (285, 311), (302, 312)]),
         ([(312, 465), (330, 464), (365, 442), (395, 424), (432, 419), (478, 428), (495, 436), (522, 453), (540, 453)],
          [(302, 312), (318, 311), (342, 296), (370, 282), (400, 274), (435, 281), (455, 294), (472, 304), (487, 304)])]
x = (np.arange(N) + 0.5) / N * 4.2 - 2.1
v = (np.arange(N) + 0.5) / N
out = np.zeros((N, N, 3))
for i, xx in enumerate(x):
    h = HUMPS[0 if xx < 0 else 1]
    t = (xx + 1.594) / 0.797 if xx < 0 else xx / 0.797  # (0: left valley, 1: crest, 2: right valley)
    t = min(max(t, 0), 2)
    front, back = (np.array([np.interp(t, AT, [q[d] for q in p]) for d in (0, 1)]) for p in h)
    s = np.clip(v / 0.88, 0, 1)
    p = back + (front - back) * s[:, None]
    face = np.clip((v - 0.88) / 0.12, 0, 1)
    p[:, 1] += np.where(v > 0.88, 2 + face * 20, 0)
    p = np.clip(p * k, 0, 1022)
    x0, y0 = p[:, 0].astype(int), p[:, 1].astype(int)
    fx, fy = (p[:, 0] - x0)[:, None], (p[:, 1] - y0)[:, None]
    out[:, i] = (im[y0, x0] * (1 - fx) + im[y0, x0 + 1] * fx) * (1 - fy) + (im[y0 + 1, x0] * (1 - fx) + im[y0 + 1, x0 + 1] * fx) * fy
out = np.clip(out * (0.55 + 0.45 * game / out.mean((0, 1))), 0, 255)
Image.fromarray(out.astype("u1")).save("custom_assets/jak1/textures/vil1_tile.jpg", quality=93)
h = np.asarray(Image.fromarray(out.astype("u1")).convert("L").filter(ImageFilter.GaussianBlur(1))).astype(float) / 255
nx, ny = (np.roll(h, 1, 1) - np.roll(h, -1, 1)) * 2, (np.roll(h, 1, 0) - np.roll(h, -1, 0)) * 2
nz = 1 / np.sqrt(nx * nx + ny * ny + 1)
Image.fromarray(((np.stack([nx * nz, ny * nz, nz], -1) * 0.5 + 0.5) * 255).astype("u1")).save("custom_assets/jak1/textures/vil1_tile_nrm.png")
