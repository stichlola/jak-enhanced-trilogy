"""A log's sawn end (rings and cracks) as a texture, from the drawing chosen for Sandover's beams.

    python scripts/enhanced/log_end.py SHEET.jpg GAME_END.png

SHEET: the 2x2 sheet of 2048 px, its top right log. GAME_END: the game's picture, for its colors."""
import sys

import numpy as np
from PIL import Image

im = np.asarray(Image.open(sys.argv[1]).convert("RGB").crop((1024, 0, 2048, 1024))).astype(float)
game = np.asarray(Image.open(sys.argv[2]).convert("RGB")).astype(float).mean((0, 1))
k, n, a = 1024 / 700, 512, np.radians(-36)
cx, cy, minor, major = 199 * k, 465 * k, 105 * k, 121 * k
y, x = np.mgrid[0:n, 0:n]
u, v = ((x + 0.5) / n * 2 - 1) / 0.94, ((y + 0.5) / n * 2 - 1) / 0.94
r = np.hypot(u, v)
f = np.minimum(1, 0.985 / np.maximum(r, 1e-6))
u, v = u * f, v * f
p, q = u * np.cos(a) + v * np.sin(a), -u * np.sin(a) + v * np.cos(a)  # (along the narrow way, the wide one)
p, q = p * minor, q * major
X, Y = cx + p * np.cos(a) - q * np.sin(a), cy + p * np.sin(a) + q * np.cos(a)
x0, y0 = X.astype(int), Y.astype(int)
fx, fy = (X - x0)[..., None], (Y - y0)[..., None]
o = (im[y0, x0] * (1 - fx) + im[y0, x0 + 1] * fx) * (1 - fy) + (im[y0 + 1, x0] * (1 - fx) + im[y0 + 1, x0 + 1] * fx) * fy
o *= (1 - 0.45 * np.clip((r - 0.88) / 0.14, 0, 1))[..., None]  # (the bark's edge)
o = np.clip(o * (0.4 + 0.6 * game / o.mean((0, 1))), 0, 255)
Image.fromarray(o.astype("u1")).save("custom_assets/jak1/textures/vil1_log_end.jpg", quality=93)
h = o.mean(2) / 255
nx, ny = (np.roll(h, 1, 1) - np.roll(h, -1, 1)) * 2.5, (np.roll(h, 1, 0) - np.roll(h, -1, 0)) * 2.5
nz = 1 / np.sqrt(nx * nx + ny * ny + 1)
m = np.stack([nx * nz, ny * nz, nz], -1) * 0.5 + 0.5
Image.fromarray((m * 255).astype("u1")).save("custom_assets/jak1/textures/vil1_log_end_nrm.png")
