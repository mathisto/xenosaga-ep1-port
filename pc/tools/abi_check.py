#!/usr/bin/env python3
"""Check that the Windows build lays out the game's data exactly as the Linux build.

The game code is one source compiled twice (build-pc/ with gcc -m32, build-win/
with i686-w64-mingw32-gcc). Its structures meet the retail data in EE RAM, the
PS2 data image (ps2_data.c) and the PC layer, so every size and offset has to
agree between the two. This reads the DWARF of each game and IOP translation
unit in both builds (objdump --dwarf=info; it reads ELF and COFF alike) and
compares, per unit, every struct, union, enum, typedef and base type: byte size,
alignment, and each member's offset, bit offset, bit size and type size.

    python3 pc/tools/abi_check.py [--linux build-pc] [--win build-win] [-v]

Exit status 0 when nothing differs. The PC layer (build-*/pc) is left out: it
includes the host's C library headers, whose types differ by design, and it
shares structures with the game only through explicit-width members.
"""
import argparse
import glob
import os
import re
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OBJDUMP = {'linux': 'objdump', 'win': 'i686-w64-mingw32-objdump'}

DIE = re.compile(r'^\s*<(\d+)><([0-9a-f]+)>: Abbrev Number: (\d+)(?: \((DW_TAG_\w+)\))?')
ATTR = re.compile(r'^\s*<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s?(.*)$')
TYPES = ('DW_TAG_structure_type', 'DW_TAG_union_type', 'DW_TAG_enumeration_type', 'DW_TAG_typedef',
         'DW_TAG_base_type')


def value(v):
    """an attribute's value as objdump prints it: the string after '(...): ', a <0x..> reference or a number"""
    if v.startswith('(indirect') or v.startswith('(inline'):
        return v.split('): ', 1)[1].strip() if '): ' in v else v
    m = re.match(r'<0x([0-9a-f]+)>', v)
    if m:
        return int(m.group(1), 16)
    m = re.match(r'(-?(?:0x[0-9a-f]+|\d+))', v)
    if m:
        return int(m.group(1), 0)
    return v.strip()


def dies(path, which):
    """{offset: [tag, attrs, children]} and the top-level offsets"""
    out = subprocess.run([OBJDUMP[which], '--dwarf=info', path], capture_output=True, text=True,
                         errors='replace').stdout
    table, top, stack, cur = {}, [], [], None
    for line in out.splitlines():
        m = DIE.match(line)
        if m:
            depth, off = int(m.group(1)), int(m.group(2), 16)
            del stack[depth:]
            if m.group(3) == '0':          # end of a children list
                cur = None
                continue
            cur = [m.group(4), {}, []]
            table[off] = cur
            if depth == 1:
                top.append(off)
            elif depth > 1 and stack:
                table[stack[-1]][2].append(off)
            stack.append(off)
            continue
        m = ATTR.match(line)
        if m and cur is not None:
            cur[1][m.group(1)] = value(m.group(2))
    return table, top


def type_size(table, off, depth=0):
    """byte size of the type at off, following typedefs, qualifiers and arrays"""
    if off is None or depth > 32 or off not in table:
        return None
    tag, a, kids = table[off]
    if 'DW_AT_byte_size' in a:
        return a['DW_AT_byte_size']
    if tag == 'DW_TAG_array_type':
        n = type_size(table, a.get('DW_AT_type'), depth + 1)
        for k in kids:
            ka = table[k][1]
            count = ka.get('DW_AT_count', ka['DW_AT_upper_bound'] + 1 if 'DW_AT_upper_bound' in ka else 0)
            n = None if n is None else n * count
        return n
    if tag in ('DW_TAG_pointer_type', 'DW_TAG_subroutine_type'):
        return 4
    return type_size(table, a.get('DW_AT_type'), depth + 1)


def type_name(table, off, depth=0):
    """short spelling of a member's type, for the report"""
    if off is None:
        return 'void'
    if depth > 8 or off not in table:
        return '?'
    tag, a, kids = table[off]
    name = a.get('DW_AT_name')
    if name and tag != 'DW_TAG_member':
        return str(name)
    if tag == 'DW_TAG_pointer_type':
        return type_name(table, a.get('DW_AT_type'), depth + 1) + '*'
    if tag == 'DW_TAG_array_type':
        dims = ''.join('[%s]' % table[k][1].get('DW_AT_count', table[k][1].get('DW_AT_upper_bound', -1) + 1)
                       for k in kids)
        return type_name(table, a.get('DW_AT_type'), depth + 1) + dims
    if tag in ('DW_TAG_const_type', 'DW_TAG_volatile_type'):
        return tag[7:-5] + ' ' + type_name(table, a.get('DW_AT_type'), depth + 1)
    if tag in ('DW_TAG_structure_type', 'DW_TAG_union_type'):
        return '%s@%s' % (tag[7:-5], a.get('DW_AT_decl_line', '?'))
    return tag[7:]


def layouts(args):
    """{key: layout} for every type a unit defines"""
    path, which = args
    table, top = dies(path, which)
    out = {}
    seen = {}

    def walk(off):
        tag, a, kids = table[off]
        if tag in TYPES and not a.get('DW_AT_declaration'):
            name = a.get('DW_AT_name') or 'anon@%s:%s' % (a.get('DW_AT_decl_line'), a.get('DW_AT_decl_column'))
            key = '%s %s' % (tag[7:].replace('_type', ''), name)
            seen[key] = seen.get(key, 0) + 1
            if seen[key] > 1:
                key += ' #%d' % seen[key]
            lay = ['size=%s' % type_size(table, off)]
            if 'DW_AT_alignment' in a:
                lay.append('align=%s' % a['DW_AT_alignment'])
            if tag == 'DW_TAG_typedef':
                lay.append('-> %s' % type_name(table, a.get('DW_AT_type')))
            for k in kids:
                ktag, ka, _ = table[k]
                if ktag == 'DW_TAG_member':
                    lay.append('%s@%s%s%s:%s(%s)' % (
                        ka.get('DW_AT_name', '<anon>'), ka.get('DW_AT_data_member_location', 0),
                        '.b%s' % ka['DW_AT_data_bit_offset'] if 'DW_AT_data_bit_offset' in ka else '',
                        '/%s' % ka['DW_AT_bit_size'] if 'DW_AT_bit_size' in ka else '',
                        type_name(table, ka.get('DW_AT_type')), type_size(table, ka.get('DW_AT_type'))))
                elif ktag == 'DW_TAG_enumerator':
                    lay.append('%s=%s' % (ka.get('DW_AT_name'), ka.get('DW_AT_const_value')))
            out[key] = ' '.join(lay)
        for k in kids:
            if table[k][0] in TYPES:
                walk(k)

    for off in top:
        walk(off)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--linux', default='build-pc')
    ap.add_argument('--win', default='build-win')
    ap.add_argument('-v', '--verbose', action='store_true', help='print both layouts of every difference')
    args = ap.parse_args()
    os.chdir(ROOT)
    units = sorted(os.path.relpath(p, os.path.join(args.linux, 'obj'))
                   for p in glob.glob(os.path.join(args.linux, 'obj', '**', '*.o'), recursive=True))
    units = [u for u in units if os.path.exists(os.path.join(args.win, 'obj', u))]
    if not units:
        sys.exit('abi_check: no unit objects in both %s/obj and %s/obj' % (args.linux, args.win))
    jobs = [(os.path.join(args.linux, 'obj', u), 'linux') for u in units] + \
           [(os.path.join(args.win, 'obj', u), 'win') for u in units]
    with ProcessPoolExecutor() as ex:
        res = list(ex.map(layouts, jobs, chunksize=4))
    lin, win = res[:len(units)], res[len(units):]
    types = diffs = 0
    for u, a, b in zip(units, lin, win):
        types += len(a)
        for key in sorted(set(a) | set(b)):
            if a.get(key) != b.get(key):
                diffs += 1
                print('%s: %s differs' % (u, key))
                if args.verbose:
                    print('  linux: %s\n  win:   %s' % (a.get(key, '(missing)'), b.get(key, '(missing)')))
    print('abi_check: %d units, %d type definitions compared, %d differences' % (len(units), types, diffs))
    return 1 if diffs else 0


if __name__ == '__main__':
    sys.exit(main())
