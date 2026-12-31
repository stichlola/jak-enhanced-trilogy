"""Sandover's rock (vil1_rock.jpg, for vil-beachrock): a painted rock face made even, repeating without seams and laid
on its side, as the game's walls have the picture's u going up (8 m a repeat, 5 across).
    python scripts/enhanced/rock_wall.py PICTURE [up|down]"""
import sys

import numpy as np
from PIL import Image, ImageFilter

im = Image.open(sys.argv[1]).convert("RGB").resize((2048, 2048), Image.LANCZOS)
OV = 256


def blur(a, r):
    pad = np.pad(a, ((r * 2, r * 2), (r * 2, r * 2), (0, 0)), mode="reflect")
    b = np.asarray(Image.fromarray(np.clip(pad, 0, 255).astype("u1")).filter(ImageFilter.GaussianBlur(r))).astype(float)
    return b[r * 2:-r * 2, r * 2:-r * 2]


a = np.asarray(im).astype(float)
a = a - blur(a, 220) + a.mean((0, 1))
# the cracks and the creases under the strata softer: the walls have blocks of their own
low = blur(a, 7)
lum = a.mean(2, keepdims=True)
dark = np.clip((lum.mean() - 8 - lum) / 60, 0, 1)
a = a + dark * (a.mean((0, 1)) - low) * .5


def seam(a, axis):
    """The end blended into the start, along the way where they differ least."""
    a = np.moveaxis(a, axis, 0)
    n = len(a) - OV
    head, tail = a[:OV], a[n:]
    d = ((head - tail) ** 2).sum(2)
    cost = d.copy()
    for j in range(1, d.shape[1]):
        p = np.pad(cost[:, j - 1], 1, constant_values=1e18)
        cost[:, j] += np.minimum(np.minimum(p[:-2], p[1:-1]), p[2:])
    cut = np.zeros(d.shape[1], int)
    cut[-1] = cost[20:-20, -1].argmin() + 20
    for j in range(d.shape[1] - 2, -1, -1):
        lo = max(cut[j + 1] - 1, 12)
        cut[j] = lo + cost[lo:min(cut[j + 1] + 2, OV - 12), j].argmin()
    w = np.clip((np.arange(OV)[:, None] - cut[None]) / 16 + .5, 0, 1)[..., None]
    out = a[:n].copy()
    out[:OV] = tail * (1 - w) + head * w
    return np.moveaxis(out, 0, axis)


a = seam(a, 0)
a = seam(a[:, 300:300 + 1120 + OV], 1)
a = (a - a.mean((0, 1))) * .95 + np.array([160, 101, 70.])
a = np.rot90(a, 1 if "down" in sys.argv else -1)
Image.fromarray(np.clip(a, 0, 255).astype("u1")).resize((2048, 1024), Image.LANCZOS).save("custom_assets/jak1/textures/vil1_rock.jpg", quality=93)
