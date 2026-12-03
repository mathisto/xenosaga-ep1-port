#!/usr/bin/env python3
"""Compare the displayed-frame hashes of runs (XENO_PC_SHOT_HASH, pc/src/pc_video.c).

    frames_cmp.py A/frames.hash B/frames.hash [C/frames.hash ...] [--from N] [--to N]

Each file has one line per vsync: "frame width height hash" (XXH3-64 of the
RGB bytes of the displayed frame). Prints, for every run against the first,
how many frames both have, how many are identical, and the first that are
not. Exit status 0 when every compared frame is identical.
"""
import argparse
import sys


def load(path):
    out = {}
    with open(path) as f:
        for line in f:
            p = line.split()
            if len(p) == 4:
                out[int(p[0])] = (int(p[1]), int(p[2]), p[3])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('files', nargs='+')
    ap.add_argument('--from', dest='lo', type=int, default=0)
    ap.add_argument('--to', dest='hi', type=int, default=1 << 31)
    ap.add_argument('--show', type=int, default=10)
    args = ap.parse_args()
    runs = [load(p) for p in args.files]
    base = runs[0]
    ok = True
    print(f'{args.files[0]}: {len(base)} frames ({min(base, default=0)}..{max(base, default=0)}), '
          f'{len(set(v[2] for v in base.values()))} distinct images')
    for path, run in zip(args.files[1:], runs[1:]):
        both = sorted(f for f in base if f in run and args.lo <= f <= args.hi)
        bad = [f for f in both if base[f] != run[f]]
        print(f'{path}: {len(run)} frames, {len(both)} compared, {len(both) - len(bad)} identical, {len(bad)} differ')
        if bad:
            ok = False
            print('   first differing frames:', ', '.join(str(f) for f in bad[:args.show]))
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
