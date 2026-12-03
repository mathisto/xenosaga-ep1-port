#!/usr/bin/env python3
"""Write the game-state regions for the state trace (XENO_PC_DET_TRACE, pc/src/pc_det.c).

    python3 pc/tools/det/det_ranges.py build-pc > build-pc/det_ranges.txt
    XENO_PC_DET_RANGES=build-pc/det_ranges.txt XENO_PC_DET_TRACE=run.det build-pc/xenosaga

One line per region, "name start size" in hex: MAIN's .data and .bss (as
linked from build-pc/ovl/main.o), each overlay's own data and bss sections,
and the IOP sound driver's .data and .bss (build-pc/iop_audio.o). The
platform layer's own globals (timers, GS memory, queues) are left out: they
differ between runs by design.

A unit's input section is one contiguous range of the output section, so its
start is found from any global symbol defined in it: the symbol's address in
the executable minus its offset in the object.
"""
import subprocess
import sys


def nm(path):
    out = subprocess.run(['nm', '--defined-only', path], check=True, capture_output=True, text=True).stdout
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            syms.append((int(parts[0], 16), parts[1], parts[2]))
    return syms


def sections(path):
    out = subprocess.run(['readelf', '-SW', path], check=True, capture_output=True, text=True).stdout
    sec = {}
    for line in out.splitlines():
        line = line.replace('[ ', '[')
        parts = line.split()
        if len(parts) > 6 and parts[0].startswith('[') and parts[0].endswith(']') and parts[1] != 'Name':
            sec[parts[1]] = (int(parts[3], 16), int(parts[5], 16))      # addr, size
    return sec


def main():
    build = sys.argv[1] if len(sys.argv) > 1 else 'build-pc'
    exe = f'{build}/xenosaga'
    exe_syms = {}
    for addr, kind, name in nm(exe):
        if kind in 'DBdb':
            exe_syms.setdefault(name, []).append(addr)
    exe_sec = sections(exe)
    for obj, tag in ((f'{build}/ovl/main.o', 'main'), (f'{build}/iop_audio.o', 'iop')):
        osec = sections(obj)
        for secname, letter in (('.data', 'D'), ('.bss', 'B')):
            if secname not in osec or osec[secname][1] == 0:
                continue
            base = None
            for value, kind, name in nm(obj):
                if kind in (letter, letter.lower()) and len(exe_syms.get(name, [])) == 1:
                    base = exe_syms[name][0] - value
                    break
            if base is None:
                print(f'det_ranges: no unique symbol locates {obj} {secname}; left out', file=sys.stderr)
                continue
            print(f'{tag}{secname.replace(".", "_")} {base:08x} {osec[secname][1]:x}')
    for name, (addr, size) in sorted(exe_sec.items(), key=lambda kv: kv[1][0]):
        if name.startswith('pc_ov') and size:
            print(f'{name} {addr:08x} {size:x}')


if __name__ == '__main__':
    main()
