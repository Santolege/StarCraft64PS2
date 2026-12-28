#!/usr/bin/env python3
"""Parallel build script for StarCraft 64 PlayStation 2 native port (STARCRAFT64.ELF)."""
from __future__ import annotations

import concurrent.futures
import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
PS2DEV = pathlib.Path(os.environ['PS2DEV'])
PS2SDK = PS2DEV / 'ps2sdk'
GSKIT = PS2DEV / 'gsKit'
RT = ROOT / 'ps2/N64ModernRuntime-ps2'
SC_UPSTREAM = ROOT / 'upstream/StarCraft64-recomp'
GEN = ROOT / 'generated/game'
PS2_SRC = ROOT / 'ps2/src'
PS2_INC = ROOT / 'ps2/include'
STAGE4_PRESET = None
for _a in sys.argv:
    if _a.startswith('--stage4-preset='):
        STAGE4_PRESET = int(_a.split('=', 1)[1])
FUNC_PROF = ('--func-prof' in sys.argv)
BENCH_STRESS = ('--bench-stress' in sys.argv) or FUNC_PROF
BENCH_SCENARIO = ('--bench-scenario' in sys.argv)
BENCH_GAMEPLAY = ('--bench-gameplay' in sys.argv) or BENCH_SCENARIO or BENCH_STRESS or (STAGE4_PRESET is not None)
PROFILE_MODE = ('--profile' in sys.argv) or BENCH_GAMEPLAY
BUILD = ROOT / (f'build/ps2_build_s4p{STAGE4_PRESET}' if STAGE4_PRESET is not None else ('build/ps2_build_fprof' if FUNC_PROF else ('build/ps2_build_stress' if BENCH_STRESS else ('build/ps2_build_scen' if BENCH_SCENARIO else ('build/ps2_build_bench' if BENCH_GAMEPLAY else ('build/ps2_build_prof' if PROFILE_MODE else 'build/ps2_build'))))))
GAME_OBJ = ROOT / ('build/game_objs_fprof' if FUNC_PROF else 'build/game_objs_o2')
DIST = ROOT / 'dist'
EXTRA_DEFS = []
if PROFILE_MODE:
    EXTRA_DEFS.append('-DSC64_PROFILE=1')
if BENCH_GAMEPLAY:
    EXTRA_DEFS.append('-DSC64_BENCH_GAMEPLAY=1')
if BENCH_SCENARIO:
    EXTRA_DEFS.append('-DSC64_BENCH_SCENARIO=1')
if BENCH_STRESS:
    EXTRA_DEFS.append('-DSC64_BENCH_STRESS=1')
if FUNC_PROF:
    EXTRA_DEFS.append('-DSC64_STRESS_FUNC_PROF=1')
if STAGE4_PRESET is not None:
    EXTRA_DEFS.append(f'-DSC64_BENCH_STAGE4_PRESET={STAGE4_PRESET}')

GCC = str(PS2DEV / 'ee/bin/mips64r5900el-ps2-elf-gcc.exe')
GXX = str(PS2DEV / 'ee/bin/mips64r5900el-ps2-elf-g++.exe')
STRIP = str(PS2DEV / 'ee/bin/mips64r5900el-ps2-elf-strip.exe')
SIZE = str(PS2DEV / 'ee/bin/mips64r5900el-ps2-elf-size.exe')

ENV = os.environ.copy()
ENV['PATH'] = (
    str(PS2DEV / 'ee/bin') + ';' +
    str(PS2DEV / 'bin') + ';' +

    ENV['PATH']
)

INCLUDES = [
    f'-I{PS2_INC}',
    f'-I{PS2_SRC}',
    f'-I{GEN}',
    f'-I{RT}/ultramodern/include',
    f'-I{RT}/librecomp/include',
    f'-I{RT}/librecomp/include/librecomp',
    f'-I{RT}/librecomp/src',
    f'-I{RT}/N64Recomp/include',
    f'-I{RT}/thirdparty',
    f'-I{RT}/thirdparty/concurrentqueue',
    f'-I{RT}/thirdparty/o1heap',
    f'-I{RT}/thirdparty/o1heap/o1heap',
    f'-I{RT}/thirdparty/miniz',
    f'-I{RT}/thirdparty/xxHash',
    f'-I{SC_UPSTREAM}/native/runtime',
    f'-I{GSKIT}/include',
    f'-I{PS2SDK}/ee/include',
    f'-I{PS2SDK}/common/include',
    f'-I{PS2SDK}/ports/include',
]

def needs_rebuild(src: pathlib.Path, obj: pathlib.Path) -> bool:
    if not obj.exists():
        return True
    return src.stat().st_mtime > obj.stat().st_mtime

def compile_task(item: tuple[pathlib.Path, pathlib.Path, str]) -> tuple[str, int, str]:
    src, obj, mode = item
    if not needs_rebuild(src, obj):
        return (src.name, 0, '')
    if mode == 'asm':
        cmd = [GCC, '-D_EE', f'-Wa,-I{PS2SDK}/iop/irx', '-c', str(src), '-o', str(obj)]
    elif mode == 'game_c':
        cmd = [
            GCC, '-D_EE', '-O2', '-G0', '-fno-strict-aliasing', '-ffp-contract=off', '-fexceptions',
            *(['-finstrument-functions'] if FUNC_PROF else []),
            '-Wno-unused-variable', '-Wno-unused-but-set-variable',
            f'-I{GEN}', f'-I{RT}/N64Recomp/include',
            '-c', str(src), '-o', str(obj)
        ]
    elif mode == 'c':
        cmd = [GCC, '-D_EE', *EXTRA_DEFS, '-O2', '-G0', *INCLUDES, '-c', str(src), '-o', str(obj)]
    else:
        cmd = [GXX, '-D_EE', *EXTRA_DEFS, '-std=c++20', '-O2', '-G0', '-fno-strict-aliasing', *INCLUDES, '-c', str(src), '-o', str(obj)]
    r = subprocess.run(cmd, env=ENV, capture_output=True, text=True)
    return (src.name, r.returncode, r.stderr)

def main() -> int:
    BUILD.mkdir(parents=True, exist_ok=True)
    GAME_OBJ.mkdir(parents=True, exist_ok=True)
    DIST.mkdir(parents=True, exist_ok=True)

    tasks: list[tuple[pathlib.Path, pathlib.Path, str]] = []
    objs: list[pathlib.Path] = []

    # 1. Generated game C files (4,245 functions, -Os)
    for c in sorted(GEN.glob('funcs_*.c')):
        obj = GAME_OBJ / (c.stem + '.o')
        tasks.append((c, obj, 'game_c'))
        objs.append(obj)

    # 2. Generated lookup.cpp
    lookup = GEN / 'lookup.cpp'
    lookup_obj = BUILD / 'gen_lookup.o'
    tasks.append((lookup, lookup_obj, 'cpp'))
    objs.append(lookup_obj)

    # 3. N64ModernRuntime (ultramodern + librecomp + o1heap)
    for src in sorted((RT / 'ultramodern/src').glob('*.cpp')):
        if src.name == 'task_win32.cpp':
            continue
        obj = BUILD / ('ultra_' + src.stem + '.o')
        tasks.append((src, obj, 'cpp'))
        objs.append(obj)

    recomp_skip = {
        'mods.cpp', 'mod_config_api.cpp', 'mod_events.cpp', 'mod_hooks.cpp',
        'mod_manifest.cpp', 'config.cpp', 'config_option.cpp', 'patcher.cpp'
    }
    for src in sorted((RT / 'librecomp/src').glob('*.cpp')):
        if src.name in recomp_skip:
            continue
        obj = BUILD / ('recomp_' + src.stem + '.o')
        tasks.append((src, obj, 'cpp'))
        objs.append(obj)

    o1heap = RT / 'thirdparty/o1heap/o1heap/o1heap.c'
    o1heap_obj = BUILD / 'o1heap.o'
    tasks.append((o1heap, o1heap_obj, 'c'))
    objs.append(o1heap_obj)

    # 4. Zero-copy PS2 S2DEX2 renderer
    for src in sorted((PS2_SRC / 'gfx_core_ps2').glob('*.cpp')):
        obj = BUILD / ('gfx_' + src.stem + '.o')
        tasks.append((src, obj, 'cpp'))
        objs.append(obj)

    # 5. PS2 platform sources & embedded IRX assembly
    for src in sorted(PS2_SRC.glob('*.cpp')):
        obj = BUILD / ('ps2_' + src.stem + '.o')
        tasks.append((src, obj, 'cpp'))
        objs.append(obj)

    for src in sorted(PS2_SRC.glob('*.c')):
        obj = BUILD / ('ps2_' + src.stem + '.o')
        tasks.append((src, obj, 'c'))
        objs.append(obj)

    irx_s = PS2_SRC / 'ps2_irx.S'
    irx_obj = BUILD / 'ps2_irx.o'
    tasks.append((irx_s, irx_obj, 'asm'))
    objs.append(irx_obj)

    print(f'Building {len(tasks)} translation units for PlayStation 2 EE...')
    errors = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        for name, rc, err in ex.map(compile_task, tasks):
            if rc != 0:
                errors.append((name, err))

    if errors:
        print(f'COMPILE FAILED ({len(errors)} files):')
        for name, err in errors[:6]:
            print(f'=== {name} ===\n{err[:1200]}')
        return 1

    print('All objects compiled! Linking STARCRAFT64.ELF...')
    elf_debug = BUILD / 'STARCRAFT64_debug.elf'
    elf_out = DIST / 'STARCRAFT64.ELF'

    link_cmd = [
        GXX, '-G0',
        f'-T{PS2SDK}/ee/startup/linkfile',
        f'-L{GSKIT}/lib',
        f'-L{PS2SDK}/ee/lib',
        f'-L{PS2SDK}/ports/lib',
        '-o', str(elf_debug),
        '-Wl,--wrap=sc64_game_8012F94C',
        '-Wl,--wrap=sc64_game_80124C48',
        '-Wl,--wrap=sc64_resident_80091400',
        '-Wl,--wrap=sc64_resident_80095970',
        '-Wl,--wrap=sc64_resident_80091300',
        *[str(o) for o in objs],
        '-Wl,--start-group',
        '-lgskit', '-ldmakit',
        '-laudsrv', '-lpad', '-lmouse', '-lkbd', '-lmc', '-lcdvd', '-lfileXio',
        '-lps2ip', '-lnetman', '-lpatches',
        '-lpthread', '-lpthreadglue', '-latomic',
        '-lstdc++', '-lc', '-lm', '-lkernel',
        '-Wl,--end-group',
    ]
    r = subprocess.run(link_cmd, env=ENV, capture_output=True, text=True)
    if r.returncode != 0:
        print('LINK FAILED:')
        print(r.stderr[:4000])
        return 1

    subprocess.run([STRIP, '--strip-all', '-o', str(elf_out), str(elf_debug)], env=ENV, check=True)
    sz = subprocess.run([SIZE, str(elf_out)], env=ENV, capture_output=True, text=True, check=True)
    print('=== LINK SUCCESS ===')
    print(sz.stdout)
    print(f'Output ELF: {elf_out} ({elf_out.stat().st_size / 1024 / 1024:.2f} MiB)')
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
