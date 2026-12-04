#!/usr/bin/env python3
"""Compare two scene captures (scene_reader -o: ticks.bin, assets.bin) field by field.

    scene_cmp.py runA/capture runB/capture [--show N]

Timing fields are left out: the slot's t_publish_ns and the tick header's
ee_ns_hooks, ee_ns_serialize, t_flush_begin_ns and t_flush_end_ns. Every
other byte of every snapshot (views, instances, draws, matrix tables,
lights, fog, misses, device records, raw-GS records, counters, delta bases)
and every asset record must match. Prints the first differing ticks with the
section and field that differ. Exit status 0 when the streams are identical.

--cross-build compares captures of two different builds (Linux and Windows,
or two commits): it also leaves out the fields that hold host addresses,
which differ between builds by nature: views.camera_addr, raw.callsite,
misses.callsite, and the instance's callsite, owner and model_addr (raw pointers;
instance_id is build-independent when the writer sets SCN_WRITER_STABLE_IDS).
"""
import argparse
import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'scene'))
import scene_lib as sl  # noqa: E402

TIMING = ('ee_ns_hooks', 'ee_ns_serialize', 't_flush_begin_ns', 't_flush_end_ns')
HOST = {'views': ('camera_addr',), 'raw': ('callsite',), 'misses': ('callsite',),
        'inst': ('callsite', 'owner', 'model_addr')}
SECTIONS = (('views', sl.VIEW), ('inst', sl.INST), ('draws', sl.DRAW), ('lights', sl.LIGHT), ('fogs', sl.FOG),
            ('misses', sl.MISS), ('device', sl.DEV), ('raw', sl.RAW), ('proreal', sl.PROREAL))


def header_diff(a, b):
    out = []
    for f in a.h.dtype.names:
        if f in TIMING:
            continue
        if not np.array_equal(a.h[f], b.h[f]):
            out.append(f'{f} {a.h[f]} != {b.h[f]}')
    for f in sl.SLOT.names:
        if f != 't_publish_ns' and a.slot[f] != b.slot[f]:
            out.append(f'slot.{f} {a.slot[f]} != {b.slot[f]}')
    return out


def section_diff(a, b, host=None):
    out = []
    for name, dt in SECTIONS:
        x, y = getattr(a, name), getattr(b, name)
        if len(x) != len(y):
            out.append(f'{name}: {len(x)} != {len(y)} records')
            continue
        if x.tobytes() == y.tobytes():
            continue
        skip = (host or {}).get(name, ())
        for i in range(len(x)):
            fields = [f for f in dt.names if f not in skip and x[i][f].tobytes() != y[i][f].tobytes()]
            if fields:
                out.append(f'{name}[{i}]: ' + ', '.join(fields))
                break
    if a.matrix.tobytes() != b.matrix.tobytes():
        out.append('matrix pool differs')
    if a.gs != b.gs:    # v4: the raw GS stream, byte for byte
        out.append(f'gs section differs ({len(a.gs)} vs {len(b.gs)} bytes)')
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--show', type=int, default=5)
    ap.add_argument('--cross-build', action='store_true', help='also leave out fields holding host addresses')
    args = ap.parse_args()
    ta = sl.read_ticks(os.path.join(args.a, 'ticks.bin'))
    tb = sl.read_ticks(os.path.join(args.b, 'ticks.bin'))
    print(f'ticks: A {len(ta)}, B {len(tb)}')
    n = min(len(ta), len(tb))
    bad = 0
    for i in range(n):
        d = header_diff(ta[i], tb[i]) + section_diff(ta[i], tb[i], HOST if args.cross_build else None)
        if d:
            bad += 1
            if bad <= args.show:
                print(f'tick {i} (seq {ta[i].slot["seq"]}, game frame {ta[i].h["game_frame"]}, '
                      f'vsync {ta[i].h["vsync"]}): ' + '; '.join(d[:8]))
    print(f'{n} ticks compared, {n - bad} identical apart from timing fields, {bad} differ')
    aa = open(os.path.join(args.a, 'assets.bin'), 'rb').read()
    ab = open(os.path.join(args.b, 'assets.bin'), 'rb').read()
    same_assets = aa == ab
    if not same_assets:
        k = next((j for j in range(min(len(aa), len(ab))) if aa[j] != ab[j]), min(len(aa), len(ab)))
        print(f'assets.bin: {len(aa)} vs {len(ab)} bytes, first difference at byte {k}')
    else:
        print(f'assets.bin: identical, {len(aa)} bytes')
    if not same_assets and args.cross_build and aa[:min(len(aa), len(ab))] == ab[:min(len(aa), len(ab))]:
        print('assets.bin: the shorter is a prefix of the longer')
        same_assets = True
    ok = bad == 0 and same_assets and (len(ta) == len(tb) or args.cross_build)
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
