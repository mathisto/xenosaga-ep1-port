#!/usr/bin/env python3
"""Cut a self-contained piece out of a scene capture (scene_reader -o: ticks.bin, assets.bin).

    scene_trim.py <capture dir> <out dir> --from P --to Q

Keeps the ticks whose displayed frame (present) is in P..Q. Matrix tables a
kept tick marks "same as the delta base" are resolved against the whole
stream; the first kept tick is rewritten with every table it uses sent in
full (delta_base_seq = ~0), so the piece reads on its own. assets.bin keeps
every asset record sent up to the last kept tick (assets are sent once, at
first sight, so a piece needs the earlier ones too). Slot and tick headers
keep their original seq, tick and frame numbers.
"""
import argparse
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scene_lib as sl  # noqa: E402

# payload sections in the order the writer lays them out (pc_scene.c)
ORDER = (('views', 'off_views', 'n_views'), ('inst', 'off_inst', 'n_inst'), ('matrix', 'off_matrix', 'n_matrix'),
         ('draws', 'off_draw', 'n_draw'), ('lights', 'off_light', 'n_light'), ('fogs', 'off_fog', 'n_fog'),
         ('misses', 'off_miss', 'n_miss'), ('device', 'off_device', 'n_device'), ('raw', 'off_raw', 'n_raw'),
         ('proreal', 'off_proreal', 'n_proreal'), ('gs', 'off_gs', 'gs_bytes'))


def keyframe(t, tables):
    """t's payload with every matrix table inlined."""
    harr = np.frombuffer(t.buf, t.h.dtype, 1).copy()
    h = harr[0]
    inst = t.inst.copy()
    pool = [t.matrix[i] for i in range(len(t.matrix))]
    for k in range(len(inst)):
        if inst[k]['matrix_first'] == 0xFFFFFFFF and inst[k]['matrix_count'] and tables[k] is not None:
            inst[k]['matrix_first'] = len(pool)
            pool.extend(tables[k])
    mat = np.array(pool, '<f4').reshape(-1, 4, 4) if pool else np.zeros((0, 4, 4), '<f4')
    parts = {'views': t.views.tobytes(), 'inst': inst.tobytes(), 'matrix': mat.tobytes(),
             'draws': t.draws.tobytes(), 'lights': t.lights.tobytes(), 'fogs': t.fogs.tobytes(),
             'misses': t.misses.tobytes(), 'device': t.device.tobytes(), 'raw': t.raw.tobytes(),
             'proreal': t.proreal.tobytes(), 'gs': bytes(t.gs)}
    h['n_matrix'] = len(mat)
    h['delta_base_seq'] = np.uint64(0xFFFFFFFFFFFFFFFF)
    pos = harr.itemsize
    body = b''
    for name, off, _ in ORDER:
        if off not in harr.dtype.names:     # v1/v2: no ProReal section; v1-v3: no GS section
            continue
        h[off] = pos
        body += parts[name]
        pos += len(parts[name])
    return harr.tobytes() + body


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--from', dest='lo', type=int, required=True)
    ap.add_argument('--to', dest='hi', type=int, required=True)
    args = ap.parse_args()
    ticks = sl.read_ticks(os.path.join(args.src, 'ticks.bin'))
    mt = sl.MatrixTables(keep=16)
    os.makedirs(args.out, exist_ok=True)
    kept, first, unresolved, last_tick = 0, True, 0, 0
    with open(os.path.join(args.out, 'ticks.bin'), 'wb') as f:
        for t in ticks:
            tables = mt.step(t)
            if not args.lo <= int(t.h['present']) <= args.hi:
                continue
            if first:
                payload = keyframe(t, tables)
                unresolved = sum(1 for k, i in enumerate(t.inst) if i['matrix_count'] and tables[k] is None)
                first = False
            else:
                payload = t.buf
            slot = np.array([t.slot], sl.SLOT)
            slot[0]['size'] = len(payload)
            f.write(slot.tobytes())
            f.write(payload)
            kept += 1
            last_tick = int(t.h['tick'])
    data = open(os.path.join(args.src, 'assets.bin'), 'rb').read()
    pos, n_assets = 0, 0
    with open(os.path.join(args.out, 'assets.bin'), 'wb') as f:
        while pos + 32 <= len(data):
            kind, size, key, aux0, aux1, tick, pad = struct.unpack_from('<IIQIIII', data, pos)
            if tick > last_tick:
                break
            f.write(data[pos:pos + 32 + size])
            n_assets += 1
            pos += 32 + size
    print(f'{kept} ticks (present {args.lo}..{args.hi}), {n_assets} assets, '
          f'{unresolved} tables unresolved in the first tick')
    sys.exit(0 if kept and not unresolved else 1)


if __name__ == '__main__':
    main()
