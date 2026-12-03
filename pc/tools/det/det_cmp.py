#!/usr/bin/env python3
"""Compare the state traces of two runs (XENO_PC_DET_TRACE, pc/src/pc_det.c).

    det_cmp.py A.det B.det [--exe build-pc/xenosaga] [--show 5]
    det_cmp.py --dumps dirA dirB --frame F [--exe build-pc/xenosaga]

Trace mode: frames are matched by the game's FrameCount. Prints how many
frames both runs traced and where they first differ: the vsync clock, the
cross-thread counters, the IOP sample clock, and each state region (with the
64 KiB chunks and the symbols in them at the first differing frame).

Dump mode (XENO_PC_DET_DUMP): byte-compares the regions both runs dumped at
frame F and lists the differing bytes by symbol.
"""
import argparse
import bisect
import os
import struct
import subprocess
import sys

COUNTERS = ['cd_reads', 'cd_sectors', 'iop_calls', 'ee_calls', 'iop_replies', 'vsyncs', 'movie_frames', 'yield_waits']
CHUNK = 65536


def read_trace(path):
    with open(path, 'rb') as f:
        data = f.read()
    magic, nreg = struct.unpack_from('<II', data, 0)
    if magic != 0x31544544:
        sys.exit(f'{path}: not a state trace')
    off = 8
    regions = []
    for _ in range(nreg):
        name, start, size, nchunks, first = struct.unpack_from('<24sIIII', data, off)
        regions.append((name.rstrip(b'\0').decode(), start, size, nchunks, first))
        off += 40
    nchunks = sum(r[3] for r in regions) + 1
    rec_size = 4 * 4 + 8 + 4 * 8 + 8 * nchunks
    frames = {}
    order = []
    while off + rec_size <= len(data):
        m, frame, vsync, seen, iop = struct.unpack_from('<IIIIQ', data, off)
        if m != 0x4D415246:
            break
        counts = struct.unpack_from('<8I', data, off + 24)
        hashes = struct.unpack_from(f'<{nchunks}Q', data, off + 56)
        if frame not in frames:
            order.append(frame)
        frames[frame] = (vsync, seen, iop, counts, hashes)
        off += rec_size
    return regions, frames, order


class Symbols:
    def __init__(self, exe):
        self.addrs, self.items = [], []
        if not exe or not os.path.exists(exe):
            return
        out = subprocess.run(['nm', '-n', '-S', '--defined-only', exe], capture_output=True, text=True).stdout
        for line in out.splitlines():
            p = line.split()
            if len(p) == 4 and p[2] in 'bBdD':
                a, s = int(p[0], 16), int(p[1], 16)
                self.addrs.append(a)
                self.items.append((a, s, p[3]))

    def find(self, addr):
        i = bisect.bisect_right(self.addrs, addr) - 1
        if i >= 0:
            a, s, n = self.items[i]
            if a <= addr < a + max(s, 1):
                return n, addr - a
        return None, 0

    def within(self, lo, hi):
        i = bisect.bisect_left(self.addrs, lo)
        out = []
        while i < len(self.items) and self.items[i][0] < hi:
            out.append(self.items[i][2])
            i += 1
        return out


def cmp_traces(a, b, exe, show):
    ra, fa, oa = read_trace(a)
    rb, fb, ob = read_trace(b)
    if [r[:3] for r in ra] != [r[:3] for r in rb]:
        print('note: the two traces have different region tables')
    common = [f for f in oa if f in fb]
    print(f'frames: A {len(fa)}, B {len(fb)}, both {len(common)} (A {oa[0] if oa else "-"}..{oa[-1] if oa else "-"})')
    sym = Symbols(exe)
    first = {}
    diffs_at = {}
    for f in common:
        va, vb = fa[f], fb[f]
        checks = [('vsync', va[0], vb[0]), ('vsyncs_seen', va[1], vb[1]), ('iop_samples', va[2], vb[2])]
        checks += [(n, x, y) for n, x, y in zip(COUNTERS, va[3], vb[3])]
        for name, x, y in checks:
            if x != y and name not in first:
                first[name] = (f, x, y)
        for name, start, size, nch, k0 in ra:
            if name in first:
                continue
            bad = [k for k in range(nch) if va[4][k0 + k] != vb[4][k0 + k]]
            if bad:
                first[name] = (f, len(bad), nch)
                diffs_at[name] = (f, [(start + k * CHUNK, min(start + (k + 1) * CHUNK, start + size)) for k in bad])
        if va[4][-1] != vb[4][-1] and 'iopmem' not in first:
            first['iopmem'] = (f, 1, 1)
    identical = not first
    print('identical' if identical else 'first differences (frame):')
    for name, val in sorted(first.items(), key=lambda kv: kv[1][0]):
        if name in diffs_at:
            print(f'  {name:14s} frame {val[0]}: {val[1]} of {val[2]} chunks')
            for lo, hi in diffs_at[name][1][:show]:
                names = sym.within(lo, hi)
                print(f'      {lo:08x}-{hi:08x} {", ".join(names[:12])}{" ..." if len(names) > 12 else ""}')
        else:
            print(f'  {name:14s} frame {val[0]}: A {val[1]} B {val[2]}')
    return identical


def cmp_dumps(da, db, frame, exe, show):
    sym = Symbols(exe)
    regions = {}
    for path in os.listdir(da):
        if path.startswith(f'f{frame:05d}_') and path.endswith('.bin'):
            regions[path[7:-4]] = path
    starts = {}
    ranges = os.environ.get('XENO_PC_DET_RANGES')
    fixed = {'eeram': 0x00100000, 'scratchpad': 0x70000000, 'vumem': 0x11000000}
    starts.update(fixed)
    if ranges and os.path.exists(ranges):
        for line in open(ranges):
            p = line.split()
            if len(p) == 3:
                starts[p[0]] = int(p[1], 16)
    for name, path in sorted(regions.items()):
        pa, pb = os.path.join(da, path), os.path.join(db, path)
        if not os.path.exists(pb):
            continue
        A, B = open(pa, 'rb').read(), open(pb, 'rb').read()
        n = min(len(A), len(B))
        diff = [i for i in range(n) if A[i] != B[i]] if A != B else []
        if not diff:
            print(f'{name}: identical ({n} bytes)')
            continue
        base = starts.get(name)
        print(f'{name}: {len(diff)} bytes differ')
        if base is None:
            continue
        by = {}
        for i in diff:
            s, o = sym.find(base + i)
            key = s or f'(no symbol) {((base + i) & ~0xFFF):08x}'
            by.setdefault(key, []).append(o if s else base + i)
        for key, offs in sorted(by.items(), key=lambda kv: -len(kv[1]))[:show * 8]:
            print(f'    {key}: {len(offs)} bytes, offsets {offs[0]:#x}..{offs[-1]:#x}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--exe', default='build-pc/xenosaga')
    ap.add_argument('--show', type=int, default=5)
    ap.add_argument('--dumps', action='store_true')
    ap.add_argument('--frame', type=int)
    args = ap.parse_args()
    if args.dumps:
        cmp_dumps(args.a, args.b, args.frame, args.exe, args.show)
    else:
        sys.exit(0 if cmp_traces(args.a, args.b, args.exe, args.show) else 1)


if __name__ == '__main__':
    main()
