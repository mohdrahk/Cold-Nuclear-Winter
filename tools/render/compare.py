#!/usr/bin/env python3
"""Compare two 640x448 GS frames: mean absolute error and the share of pixels
whose largest channel difference is above 16. A frame compared with itself
must print 0 and 0.0000%."""
import argparse
import sys

import numpy as np
from PIL import Image


def load(path):
    image = Image.open(path).convert("RGB")
    return np.asarray(image, dtype=np.int16)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--heatmap", help="write the per-pixel max channel difference as a PNG")
    args = ap.parse_args()

    a = load(args.a)
    b = load(args.b)
    if a.shape != b.shape:
        sys.exit(f"size mismatch: {args.a} {a.shape[1]}x{a.shape[0]} vs {args.b} {b.shape[1]}x{b.shape[0]}")
    diff = np.abs(a - b)
    mae = float(diff.mean())
    max_channel = diff.max(axis=2)
    share = float((max_channel > 16).mean() * 100.0)
    print(f"mean_absolute_error {mae:.4f}")
    print(f"pixels_gt16 {share:.4f}%")
    if args.heatmap:
        heat = np.clip(max_channel * 4, 0, 255).astype(np.uint8)
        Image.fromarray(heat, "L").save(args.heatmap)
        print(f"heatmap {args.heatmap}")


if __name__ == "__main__":
    main()
