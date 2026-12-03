"""Compares two runs' shots frame by frame: identical, or how many pixels differ.

    cmpshots.py <shots A> <shots B> [--from N] [--to N] [--prefix frame_]
    cmpshots.py <shots A> <shots B> --align     (every-frame windows: best frame shift)
"""
import argparse
import os
import numpy as np
from PIL import Image

def content(da, db):
    """Distinct images in A's window that also appear somewhere in B's window."""
    def hashes(d):
        return [np.asarray(Image.open(os.path.join(d, f))).tobytes().__hash__()
                for f in sorted(os.listdir(d)) if f.startswith("frame_")]
    ha, hb = hashes(da), set(hashes(db))
    ua = set(ha)
    return len(ua & hb), len(ua), len(ha)


def align(da, db, max_shift=150):
    """Every-frame windows: the frame shift k (B frame n+k vs A frame n) with the most identical frames."""
    fa = {int(f[6:11]): f for f in os.listdir(da) if f.startswith("frame_")}
    fb = {int(f[6:11]): f for f in os.listdir(db) if f.startswith("frame_")}
    load = {}

    def get(d, f):
        k = (d, f)
        if k not in load:
            load[k] = np.asarray(Image.open(os.path.join(d, f))).tobytes().__hash__()
        return load[k]
    best = None
    for k in range(-max_shift, max_shift + 1):
        pairs = [(n, n + k) for n in fa if n + k in fb]
        if len(pairs) < 20:
            continue
        same = sum(get(da, fa[n]) == get(db, fb[m]) for n, m in pairs)
        if best is None or same > best[1]:
            best = (k, same, len(pairs))
    return best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--from", dest="lo", type=int, default=0)
    ap.add_argument("--to", dest="hi", type=int, default=1 << 30)
    ap.add_argument("--align", action="store_true")
    ap.add_argument("--prefix", default="frame_")
    a = ap.parse_args()
    if a.align:
        k, same, n = align(a.a, a.b)
        print(f"best shift {k:+d} frames: {same} of {n} frame pairs identical")
        m, u, n = content(a.a, a.b)
        print(f"content: {m} of {u} distinct images in A's {n}-frame window also appear in B's window")
        return
    names = sorted(set(f for f in os.listdir(a.a) if f.startswith(a.prefix) and f.endswith(".ppm")) & set(os.listdir(a.b)))
    same = 0
    diffs = []
    for f in names:
        n = int(f[len(a.prefix):-4])
        if not (a.lo <= n <= a.hi):
            continue
        x = np.asarray(Image.open(os.path.join(a.a, f)))
        y = np.asarray(Image.open(os.path.join(a.b, f)))
        if x.shape == y.shape and np.array_equal(x, y):
            same += 1
        else:
            d = int((x != y).any(-1).sum()) if x.shape == y.shape else -1
            diffs.append((n, d))
    tot = same + len(diffs)
    print(f"{tot} common frames, {same} identical, {len(diffs)} differ")
    if diffs:
        print("first differing:", diffs[:12])
        print("differing pixels: max", max(d for _, d in diffs), "median", sorted(d for _, d in diffs)[len(diffs) // 2])


if __name__ == "__main__":
    main()
