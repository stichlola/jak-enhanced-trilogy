"""The beach tuft's leaf, from the chosen drawing (a leaf laid flat on white): its picture, the background
filled with the leaf's own colors, and its outline for beach_props.py.
    python scripts/enhanced/beach_leaf.py DRAWING.jpg"""
import json
import sys

import cv2
import numpy as np

OUT = "custom_assets/jak1/textures/bch_leaf.jpg"
im = cv2.resize(cv2.imread(sys.argv[1]), (1024, 1024), interpolation=cv2.INTER_AREA)
mask = ((im.max(2).astype(int) - im.min(2) > 30) | (im.max(2) < 190)).astype(np.uint8)
leaf = mask  # (the narrow gaps between its lobes are closed for the outline, not for the colors)
mask = cv2.morphologyEx(mask, cv2.MORPH_CLOSE, np.ones((9, 9), np.uint8))
outer = max(cv2.findContours(mask, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_NONE)[0], key=cv2.contourArea)
x, y, w, h = cv2.boundingRect(outer)
# the colors just inside the rim go out over the white
core = cv2.erode(leaf, np.ones((5, 5), np.uint8))
_, near = cv2.distanceTransformWithLabels(1 - core, cv2.DIST_L2, 5, labelType=cv2.DIST_LABEL_PIXEL)
table = np.zeros((near.max() + 1, 3), np.uint8)
table[near[core > 0]] = im[core > 0]
full = np.where(core[..., None] > 0, im, table[near])
soft = cv2.GaussianBlur(full, (0, 0), 3)
full = np.where(core[..., None] > 0, full, soft)
crop = full[y:y + h, x:x + w]
cv2.imwrite(OUT, cv2.resize(crop, (512, 1024), interpolation=cv2.INTER_AREA), [cv2.IMWRITE_JPEG_QUALITY, 90])
line = cv2.approxPolyDP(outer, 11, True)[:, 0]
pts = [[round(float((a - x) / w), 4), round(float(1 - (b - y) / h), 4)] for a, b in line]
json.dump({"aspect": round(w / h, 4), "outline": pts}, open("scripts/enhanced/beach_leaf.json", "w"))
print("leaf", w, h, "outline", len(pts), "mean", im[core > 0].mean(0)[::-1].round())
