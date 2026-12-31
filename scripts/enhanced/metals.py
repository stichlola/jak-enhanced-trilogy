"""The painted metals of Sandover's mirror and the jungle machine's rings (vil1_metals.jpg): four squares, iron,
bronze / steel, and the worn edges (light bronze, light iron) with the dark of the seams."""
import numpy as np
from PIL import Image, ImageFilter

rng = np.random.default_rng(5)
N = 512


def noise(cx, cy, seed=0):
    g = (rng.random((cy, cx)) * 255).astype("u1")
    return np.asarray(Image.fromarray(np.pad(g, 1, mode="wrap")).resize((N + 64, N + 64), Image.BICUBIC).crop((32, 32, N + 32, N + 32))).astype(float) / 255


def metal(base, warm, cool, rust):
    big, mid, fine = noise(4, 4), noise(11, 14), noise(48, 60)
    strokes = noise(9, 70) * .6 + noise(60, 8) * .4
    # (flat patches with hard rims, as brush strokes)
    patch = np.floor((big * .5 + mid * .3 + strokes * .3) * 7) / 7
    k = (patch - patch.mean()) * .6 + (fine - .5) * .1
    c = np.array(base, float) * (1 + k[..., None])
    w = np.clip((noise(6, 6) - .55) * 5, 0, 1)[..., None]
    c = c * (1 - w * .5) + np.array(warm, float) * w * .5 * (1 + k[..., None])
    w = np.clip((noise(5, 7) - .6) * 5, 0, 1)[..., None]
    c = c * (1 - w * .45) + np.array(cool, float) * w * .45
    w = np.clip((noise(20, 24) * .6 + noise(5, 5) * .4 - .66) * 9, 0, 1)[..., None]
    c = c * (1 - w * .3) + np.array(rust, float) * w * .3
    # scratches
    for _ in range(26):
        x, y, a, l = rng.random() * N, rng.random() * N, rng.random() * 3.14, rng.integers(12, 60)
        i = np.arange(l)
        px, py = (x + np.cos(a) * i).astype(int) % N, (y + np.sin(a) * i).astype(int) % N
        c[py, px] *= 1.3
    return c


a = metal((80, 74, 76), (98, 78, 68), (74, 84, 96), (122, 76, 50))
b = metal((116, 86, 68), (142, 98, 70), (84, 88, 92), (150, 92, 56))
s = metal((74, 82, 88), (96, 84, 76), (70, 92, 112), (118, 80, 58))
e = np.zeros((N, N, 3))
e[:, :180] = metal((188, 148, 118), (200, 150, 110), (150, 140, 134), (150, 100, 70))[:, :180]
e[:, 180:360] = metal((146, 142, 146), (160, 142, 128), (130, 146, 160), (140, 104, 80))[:, 180:360]
e[:, 360:] = metal((34, 30, 32), (44, 34, 30), (30, 34, 40), (52, 38, 30))[:, 360:]
o = np.clip(np.vstack([np.hstack([a, b]), np.hstack([s, e])]), 0, 255).astype("u1")
Image.fromarray(o).filter(ImageFilter.GaussianBlur(.6)).save("custom_assets/jak1/textures/vil1_metals.jpg", quality=93)
