"""Sandover's ground and wall pictures from a 2x2 choice sheet: seamless, in the game texture's mean color.

    python scripts/enhanced/tile_textures.py SAND_SHEET WALL_SHEET GAME_TEXTURES_DIR

SAND_SHEET / WALL_SHEET: square pictures of four versions each; the sand is the first one, the wall is
the first (plain) with the third's fallen plaster laid on it as two more tiles. The tiles of a wall share
their rims, so any of them goes beside any other (EnhancedRounded.cpp's "textures" deals them out).
GAME_TEXTURES_DIR: <name>.png of the game's own, for their mean colors. Writes
custom_assets/jak1/textures/*.jpg and their normal and roughness maps (*_nrm.png, pbr_maps.py).
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image
from scipy import ndimage

sys.path.insert(0, str(Path(__file__).parent))
import pbr_maps

OUT = Path(__file__).resolve().parents[2] / "custom_assets/jak1/textures"
N = 1024


def load(p, box=None):
    m = Image.open(p).convert("RGB")
    return np.asarray(m.crop(box) if box else m).astype(np.float32)


def seamless(a, n, flat):
    """a's low frequencies (over `flat` of its size) removed, its rims faded into one another."""
    low = np.stack([ndimage.gaussian_filter(a[..., c], a.shape[0] * flat, mode="reflect") for c in range(3)], -1)
    a = a - low + low.mean((0, 1))
    k = a.shape[0] // 6
    w = np.linspace(0, 1, k, dtype=np.float32)
    w = w * w * (3 - 2 * w)
    for ax in (0, 1):
        a = np.moveaxis(a, ax, 0)
        ww = w[:, None, None]
        mix = a[-k:] * (1 - ww) + a[:k] * ww
        # (two pictures averaged lose contrast: given back)
        m = mix.mean((0, 1))
        mix = m + (mix - m) / np.sqrt(ww**2 + (1 - ww) ** 2)
        a = np.moveaxis(np.concatenate([mix, a[k:-k]]), 0, ax)
    return np.asarray(Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).resize((n, n), Image.LANCZOS)).astype(np.float32)


def save(a, name):
    p = OUT / f"{name}.jpg"
    Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).save(p, quality=92)
    pbr_maps.make_map(p, OUT / f"{name}_nrm.png", 0.5)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    sand, wall, game = sys.argv[1], sys.argv[2], Path(sys.argv[3])
    want = lambda n: load(game / f"{n}.png").mean((0, 1))
    s = seamless(load(sand, (150, 150, 1010, 1010)), N, 0.25)
    # (its light and dark only, on the game's own tint, and a grain it's too smooth without)
    lum = s @ np.array([0.3, 0.59, 0.11], np.float32)
    grain = np.random.default_rng(1).normal(size=(N, N)).astype(np.float32)
    grain = ndimage.gaussian_filter(grain, 0.8, mode="wrap") * 2.2 + ndimage.gaussian_filter(grain, 2.5, mode="wrap") * 3
    lum = lum / lum.mean() * (1 + 0.035 * grain)
    save(lum[..., None] * want("vil-beach-01"), "vil1_sand")

    plain = seamless(load(wall, (170, 130, 1000, 960)), N, 0.2)
    gain = want("vil-wallplaster") / plain.mean((0, 1))
    save(plain * gain, "vil1_plaster")
    # the fallen plaster: (box in the sheet, where on the tile, size on the tile)
    e3 = load(wall)
    yy, xx = np.mgrid[0:N, 0:N].astype(np.float32)
    for name, bits in (("vil1_plaster_fallen", [((90, 1100, 610, 1550), (70, 120), 1.7)]),
                       ("vil1_plaster_fallen2", [((740, 1070, 990, 1330), (500, 50), 1.9),
                                                 ((370, 1500, 730, 1720), (100, 560), 1.9)])):
        t = plain.copy()
        for (x0, y0, x1, y1), (px, py), k in bits:
            a = np.asarray(Image.fromarray(e3[y0:y1, x0:x1].astype(np.uint8)).resize((int((x1 - x0) * k), int((y1 - y0) * k)), Image.LANCZOS)).astype(np.float32)
            h, w = a.shape[:2]
            rim = np.concatenate([a[:12].reshape(-1, 3), a[-12:].reshape(-1, 3)])
            a = a + plain.mean((0, 1)) - np.median(rim, 0)
            e = np.minimum.reduce([xx[:h, :w], w - 1 - xx[:h, :w], yy[:h, :w], h - 1 - yy[:h, :w]]) / 60
            m = np.clip(e, 0, 1)[..., None]
            t[py:py + h, px:px + w] = t[py:py + h, px:px + w] * (1 - m) + a * m
        save(t * gain, name)


main()
