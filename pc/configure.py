#!/usr/bin/env python3
"""Generate the native Linux (i386) build of the game code: build-pc/build.ninja.

    python3 pc/configure.py && ninja -f build-pc/build.ninja

or the Windows build (i686-w64-mingw32, 32-bit like the Linux one; see
pc/windows/README.md): build-win/build.ninja -> build-win/xenosaga-game.exe.

    python3 pc/configure.py --target win32 [--sdl2 <SDL2-devel-2.x.y-mingw folder>]
    ninja -f build-win/build.ninja

Separate from the PS2 matching build (./configure.py && ninja): it reads the
same src/ and include/, writes only build-pc/, and never touches build/.

Pipeline per game TU (src/main/*.c, src/ov*/*.c):
    gcc -m32 -E (XENO_PC, SKIP_ASM, pc_prelude.h)   -> obj/<unit>/<tu>.i
    pc/tools/sigscan.py --db (all TUs, once)         -> sigdb.json
    pc/tools/pcfix.py (EE dialect + asm -> C)        -> obj/<unit>/<tu>.pc.i
    gcc -m32 -c                                      -> obj/<unit>/<tu>.o
Each overlay is pre-linked (ld -r) and the names it shares with MAIN or another
overlay are made local to it, address aliases and MAIN->overlay thunks added
(pc/tools/link_glue.py), then everything is
linked with the pc/ platform layer into build-pc/xenosaga.
"""
import argparse
import glob
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
UNITS = ['main', 'ov01', 'ov02', 'ov10', 'ov11', 'ov12']
# Gameplay options (xmod/, see xmod/README.md): compiled into the unit whose
# code they call, through the same pipeline as the game TUs.
XMOD_DIRS = {'main': ['xmod/common', 'xmod/main'], 'ov01': ['xmod/ov01']}


def unit_sources(u):
    """(source, object base name) of every TU of unit u."""
    out = [(src, os.path.splitext(os.path.basename(src))[0]) for src in sorted(glob.glob(f'src/{u}/*.c'))]
    for d in XMOD_DIRS.get(u, []):
        out += [(src, 'xmod_' + os.path.splitext(os.path.basename(src))[0]) for src in sorted(glob.glob(f'{d}/*.c'))]
    return out

COMMON_CPP = '-m32 -std=gnu89 -DXENO_PC=1 -DSKIP_ASM -include pc/include/pc_prelude.h -Ipc/include -Iinclude -I.'
GAME_CFLAGS = ('-m32 -msse2 -mfpmath=sse -std=gnu89 -fpermissive -g -O1 -fno-strict-aliasing -fwrapv -fcommon '
               '-fno-pie -fno-pic -fno-stack-protector -malign-double -flax-vector-conversions -fno-omit-frame-pointer -fno-builtin -w')
# IOP sound driver (src/audio): IOP int/long/pointers are 32-bit like i386, so it
# compiles as is; every symbol gets an iop_ prefix (its imports are pc/src/pc_iop_*.c).
IOP_CFLAGS = ('-m32 -std=gnu89 -g -O1 -fno-strict-aliasing -fwrapv -fcommon -fno-pie -fno-pic '
              '-fno-stack-protector -fno-builtin -w -DXENO_PC=1 -Iinclude')
PC_CFLAGS = '-m32 -fno-pie -fno-pic -fno-stack-protector -std=gnu11 -g -O2 -msse2 -mfpmath=sse -Wall -Wno-unused -Ipc/include -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64'

# Windows: the same code and flags through MinGW-w64. MinGW's i386 defaults
# differ from Linux in one way that changes struct layouts: -mms-bitfields is
# on, so it is turned off (double and long long already align to 8, as
# -malign-double gives the game TUs on Linux; the platform layer shares
# structs with the game only through explicit-width members, pc_platform.h).
# pc/tools/abi_check.py compares the two builds' DWARF layouts.
WIN_CC = 'i686-w64-mingw32-gcc'
WIN_FLAGS = ' -mno-ms-bitfields'
# The exe is based at 0x000F0000 and its first section is the PS2's EE RAM
# window, 0x00100000-0x02000000 (pc_memory.c): Windows maps the image before
# anything else, so nothing (heaps, stacks, DLLs) can take those addresses.
WIN_IMAGE_BASE = 0x000F0000
WIN_EERAM_END = 0x02000000
WIN_LDFLAGS = (f'-Wl,--image-base,{WIN_IMAGE_BASE:#x} -Wl,--disable-dynamicbase -Wl,--large-address-aware '
               '-Wl,--stack,0x800000 -mwindows')


def win_linker_script(out):
    """MinGW ld's default script with the EE RAM section first, at the image
    base + 0x1000, and the symbols the Linux build gets from GNU ld:
    __executable_start (the code start), __start_/__stop_pc_ovXX_data/bss
    (each overlay's own data, pc_core.c pc_ovl_reset)."""
    t = subprocess.run(['i686-w64-mingw32-ld', '--verbose'], check=True, capture_output=True, text=True).stdout
    t = t.split('=' * 50)[1]

    def sub(old, new):
        nonlocal t
        if t.count(old) != 1:
            sys.exit(f'pc/configure.py: unexpected MinGW default linker script ({old!r})')
        t = t.replace(old, new)

    ovl = [u for u in UNITS if u != 'main']
    sub('.text  __image_base__ + ( __section_alignment__ < 0x1000 ? . : __section_alignment__ ) :\n  {\n',
        '/* PS2 EE RAM window (pc_memory.c), uninitialized: no file space */\n'
        '  .eeram __image_base__ + __section_alignment__ (NOLOAD) : { *(.eeram) }\n'
        f'  ASSERT(. == {WIN_EERAM_END:#x}, "EE RAM window does not end at {WIN_EERAM_END:#x}")\n'
        '  .text ALIGN(__section_alignment__) :\n  {\n    ___executable_start = . ;\n')
    sub('    __data_start__ = . ;\n',
        '    __data_start__ = . ;\n' + ''.join(
            f'    ___start_pc_{u}_data = . ; *(pc_{u}_data) ___stop_pc_{u}_data = . ;\n' for u in ovl))
    sub('    __bss_start__ = . ;\n',
        '    __bss_start__ = . ;\n' + ''.join(
            f'    ___start_pc_{u}_bss = . ; *(pc_{u}_bss) ___stop_pc_{u}_bss = . ;\n' for u in ovl))
    # C's _end (nml_model_set.c: is a pointer inside the executable's code or
    # data?) at the end of .bss, which follows .text, .data and .rdata (the
    # script's own end symbols sit in .endjunk, which the link discards)
    sub('    __bss_end__ = . ;\n', '    __bss_end__ = . ;\n    __end = . ;\n')
    with open(out, 'w') as fh:
        fh.write('/* Generated by pc/configure.py from i686-w64-mingw32-ld --verbose -- do not edit */\n' + t)


def main():
    ap = argparse.ArgumentParser(description='Generate the PC build of the game: build-pc/ (Linux) or build-win/ (Windows).')
    ap.add_argument('--target', choices=('linux32', 'win32'), default='linux32')
    ap.add_argument('--sdl2', help='win32: the SDL2-devel-2.x.y-mingw folder (default: build-win/sdk/sdl2/SDL2-2.*)')
    args = ap.parse_args()
    os.chdir(ROOT)
    win = args.target == 'win32'
    out = 'build-win' if win else 'build-pc'
    os.makedirs(os.path.join(ROOT, out), exist_ok=True)
    py = sys.executable
    if win:
        sdl2 = args.sdl2 or (sorted(glob.glob('build-win/sdk/sdl2/SDL2-2.*')) or [''])[-1]
        sdl2 = os.path.join(sdl2, 'i686-w64-mingw32')
        if not os.path.isdir(os.path.join(sdl2, 'include', 'SDL2')):
            sys.exit(f'pc/configure.py: no SDL2 MinGW package at {sdl2} (see pc/windows/README.md; --sdl2)')
        sdl2 = os.path.relpath(sdl2)
        win_linker_script(os.path.join(out, 'game.ld'))
        cc = WIN_CC
        cpp_flags, game_cflags, iop_cflags = COMMON_CPP, GAME_CFLAGS + WIN_FLAGS, IOP_CFLAGS + WIN_FLAGS
        # xxhash.h is header-only (XXH_INLINE_ALL): the host's copy, alone in
        # build-win/include so no other Linux header can leak into the build
        inc = os.path.join(out, 'include')
        os.makedirs(inc, exist_ok=True)
        if not os.path.exists(os.path.join(inc, 'xxhash.h')):
            if not os.path.exists('/usr/include/xxhash.h'):
                sys.exit('pc/configure.py: xxhash.h not found (apt install libxxhash-dev)')
            os.symlink('/usr/include/xxhash.h', os.path.join(inc, 'xxhash.h'))
        pc_cflags = (PC_CFLAGS + WIN_FLAGS + ' -D__USE_MINGW_ANSI_STDIO=1 -D_POSIX_THREAD_SAFE_FUNCTIONS'
                     f' -I{sdl2}/include -I{inc}')
    else:
        cc = 'gcc'
        cpp_flags, game_cflags, iop_cflags, pc_cflags = COMMON_CPP, GAME_CFLAGS, IOP_CFLAGS, PC_CFLAGS
    L = []
    w = L.append
    w('# Generated by pc/configure.py -- do not edit')
    w(f'root = {ROOT}')
    w(f'builddir = {out}')
    w(f'cpp_flags = {cpp_flags}')
    w(f'game_cflags = {game_cflags}')
    w(f'pc_cflags = {pc_cflags}')
    w(f'iop_cflags = {iop_cflags}')
    if win:
        w(f'host_pc_cflags = {PC_CFLAGS}')
    w(f'py = {py} -B')
    w('')
    w('rule cpp')
    w(f'  command = {cc} $cpp_flags -E $in -o $out -MD -MF $out.d -MT $out')
    w('  depfile = $out.d')
    w('  deps = gcc')
    w('  description = CPP $in')
    w('rule sigdb')
    w('  command = $py pc/tools/sigscan.py --db $out $in')
    w('  description = SIGDB (float/int parameter order of every definition)')
    w('  restat = 1')
    w('rule pcfix')
    w(f'  command = $py pc/tools/pcfix.py $in $out --report $out.json --sigdb {out}/sigdb.json'
      + (' --label-prefix _' if win else ''))
    w('  description = PCFIX $in')
    w('rule cc_game')
    w(f'  command = {cc} $game_cflags -x cpp-output -c $in -o $out')
    w('  description = CC $in')
    w('rule cc_pc')
    w(f'  command = {cc} $pc_cflags -c $in -o $out -MD -MF $out.d')
    w('  depfile = $out.d')
    w('  deps = gcc')
    w('  description = CC(pc) $in')
    w('rule ldr')
    w('  command = ' + ('i686-w64-mingw32-ld' if win else 'ld -m elf_i386') + ' -r -d -o $out $in')
    w('  description = LD -r $out')
    w('rule cc_iop')
    w(f'  command = {cc} $iop_cflags -c $in -o $out -MD -MF $out.d')
    w('  depfile = $out.d')
    w('  deps = gcc')
    w('  description = CC(iop) $in')
    if win:
        # COFF symbols carry the C prefix `_`: objcopy works on the full names
        w('rule iop_module')
        w('  command = i686-w64-mingw32-ld -r -o $out.tmp $in && i686-w64-mingw32-objcopy -L _Module $out.tmp $out && rm -f $out.tmp')
        w('  description = LD -r (IOP module) $out')
        w('rule iop_prefix')
        w('  command = i686-w64-mingw32-ld -r -o $out.tmp $in && i686-w64-mingw32-nm $out.tmp '
          "| awk '$$NF ~ /^_/ { print $$NF, \"_iop_\" substr($$NF, 2) }' | sort -u > $out.syms "
          '&& i686-w64-mingw32-objcopy --redefine-syms=$out.syms $out.tmp $out && rm -f $out.tmp $out.syms')
        w('  description = IOP symbols -> iop_* $out')
        w('rule link_glue')
        w(f'  command = $py pc/tools/link_glue.py --target win32 --out-dir {out}/ovl $in')
        w('  description = LINK-GLUE (aliases, overlay thunks)')
        w('rule as_pc')
        w(f'  command = {cc} -c $in -o $out')
        w('  description = AS $in')
        # vu1gen is a build-time tool: it runs here, so it is built for the host
        w('rule host_cc')
        w('  command = gcc -m32 -c $in -o $out')
        w('  description = CC(host) $in')
        w('rule vu1gen_cc')
        w('  command = gcc $host_pc_cflags -no-pie -DVU1_GEN -o $out $in -lm -Wl,--unresolved-symbols=ignore-all')
        w('  description = CC vu1gen')
        w('rule windres')
        w('  command = i686-w64-mingw32-windres -I pc/windows $in -O coff -o $out')
        w('  description = WINDRES $in')
    else:
        w('rule iop_module')
        w('  command = ld -m elf_i386 -r -o $out.tmp $in && objcopy -L Module $out.tmp $out && rm -f $out.tmp')
        w('  description = LD -r (IOP module) $out')
        w('rule iop_prefix')
        w('  command = ld -m elf_i386 -r -o $out.tmp $in && objcopy --prefix-symbols=iop_ $out.tmp $out && rm -f $out.tmp')
        w('  description = IOP symbols -> iop_* $out')
        w('rule link_glue')
        w('  command = $py pc/tools/link_glue.py --out-dir build-pc/ovl $in')
        w('  description = LINK-GLUE (aliases, overlay thunks)')
        w('rule as_pc')
        w('  command = gcc -m32 -c $in -o $out')
        w('  description = AS $in')
        w('rule vu1gen_cc')
        w('  command = gcc $pc_cflags -no-pie -DVU1_GEN -o $out $in -lm -Wl,--unresolved-symbols=ignore-all')
        w('  description = CC vu1gen')
    w('rule vu1gen_run')
    w('  command = $in > $out.tmp && mv $out.tmp $out')
    w('  description = VU1GEN (microcode -> C)')
    w('rule link')
    if win:
        # winpthreads static, so the folder needs only SDL2.dll next to the exe
        w(f'  command = {cc} -g -o $out $in -static-libgcc -Wl,-Bstatic -lpthread -Wl,-Bdynamic '
          f'-L{sdl2}/lib -lSDL2 -lsynchronization -lm $ldflags')
    else:
        w('  command = gcc -m32 -no-pie -g -o $out $in -lm -lpthread -lSDL2 $ldflags')
    w('  description = LINK $out')
    w('')
    pcfix_deps = 'pc/tools/pcfix.py pc/tools/asm2c.py pc/tools/ctok.py pc/tools/asmparse.py'
    unit_objs = {}
    all_i = [f'{out}/obj/{u}/{base}.i' for u in UNITS for _src, base in unit_sources(u)]
    w(f'build {out}/sigdb.json: sigdb {" ".join(all_i)} | pc/tools/sigscan.py pc/tools/ctok.py')
    for u in UNITS:
        objs = []
        for src, base in unit_sources(u):
            i = f'{out}/obj/{u}/{base}.i'
            pi = f'{out}/obj/{u}/{base}.pc.i'
            o = f'{out}/obj/{u}/{base}.o'
            w(f'build {i}: cpp {src}')
            if src.startswith('xmod/'):
                w('  cpp_flags = $cpp_flags -Ixmod/include')
            w(f'build {pi}: pcfix {i} | {pcfix_deps} {out}/sigdb.json')
            w(f'build {o}: cc_game {pi}')
            objs.append(o)
        unit_objs[u] = objs
        w(f'build {out}/{u}.r.o: ldr {" ".join(objs)}')
    w('build game-objs: phony ' + ' '.join(o for u in UNITS for o in unit_objs[u]))
    ovl_in = ' '.join(f'{out}/{u}.r.o' for u in UNITS)
    ovl_out = ' '.join(f'{out}/ovl/{u}.o' for u in UNITS)
    w(f'build {ovl_out} {out}/ovl/ovl_thunks.S {out}/ovl/ps2_data.c {out}/ovl/ps2_data_full.c {out}/ovl/abs_syms.ld: '
      f'link_glue {ovl_in} | pc/tools/link_glue.py')
    w(f'build {out}/ovl/ovl_thunks.o: as_pc {out}/ovl/ovl_thunks.S')
    w(f'build {out}/ovl/ps2_data.o: as_pc {out}/ovl/ps2_data.c')
    # with the retail bytes: build-time tools only (vu1gen), never linked into the game
    w(f'build {out}/ovl/ps2_data_full.o: {"host_cc" if win else "as_pc"} {out}/ovl/ps2_data_full.c')
    ovl_out += f' {out}/ovl/ovl_thunks.o {out}/ovl/ps2_data.o'
    pc_objs = []
    # IOP sound driver: SSD and RSSD modules, each pre-linked with its Module
    # record made local, then joined with every symbol prefixed iop_
    iop_mods = []
    for mod in ('ssd', 'rssd'):
        objs = []
        for src in sorted(glob.glob(f'src/audio/{mod}/*.c')):
            base = os.path.splitext(os.path.basename(src))[0]
            o = f'{out}/obj/iop/{base}.o'
            w(f'build {o}: cc_iop {src}')
            objs.append(o)
        w(f'build {out}/iop_{mod}.r.o: iop_module {" ".join(objs)}')
        iop_mods.append(f'{out}/iop_{mod}.r.o')
    w(f'build {out}/iop_audio.o: iop_prefix {" ".join(iop_mods)}')
    pc_objs.append(f'{out}/iop_audio.o')
    # VU1 microprograms translated to C ahead of time (pc_vu1.c includes it)
    w(f'build {out}/gen/vu1gen: vu1gen_cc pc/src/pc_vu1.c pc/tools/vu1gen_stubs.c {out}/ovl/ps2_data_full.o')
    w(f'build {out}/gen/vu1_aot.inc: vu1gen_run {out}/gen/vu1gen')
    for src in sorted(glob.glob('pc/src/*.c')):
        base = os.path.splitext(os.path.basename(src))[0]
        if base == 'pc_win32' and not win:
            continue
        o = f'{out}/pc/{base}.o'
        if base == 'pc_vu1':
            w(f'build {o}: cc_pc {src} | {out}/gen/vu1_aot.inc')
            w(f'  pc_cflags = $pc_cflags -I{out}/gen')
        else:
            w(f'build {o}: cc_pc {src}')
        pc_objs.append(o)
    if win:
        exe = f'{out}/xenosaga-game.exe'
        # the UTF-8 code page and DPI manifest the launcher has
        w(f'build {out}/game.res.o: windres pc/windows/game.rc | pc/windows/launcher.manifest')
        pc_objs.append(f'{out}/game.res.o')
        w(f'build {exe}: link {ovl_out} {" ".join(pc_objs)} | {out}/game.ld')
        w(f'  ldflags = -Wl,-T,{out}/game.ld -Wl,{out}/ovl/abs_syms.ld {WIN_LDFLAGS}')
    else:
        exe = 'build-pc/xenosaga'
        w(f'build {exe}: link {ovl_out} {" ".join(pc_objs)}')
        w('  ldflags = -Wl,build-pc/ovl/abs_syms.ld')
    w(f'default {exe}')
    w('build configure: phony')
    with open(os.path.join(ROOT, out, 'build.ninja'), 'w') as fh:
        fh.write('\n'.join(L) + '\n')
    print(f'wrote {out}/build.ninja:', sum(len(v) for v in unit_objs.values()), 'game TUs,',
          len(pc_objs), 'pc sources')


if __name__ == '__main__':
    main()
