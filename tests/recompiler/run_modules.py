"""End-to-end check of our generator and loader on a program in two modules (no game files).

two_main.c (as an LZ4-compressed NSO) and two_renderer.c (as an NRO), both without frame descriptions and with packed
relocations -> recompiler/generate.py -> x86-64, loaded and linked by runtime/loader, compared with the original on an emulated
Cortex-A57. Then damaged and wrong files, which must be refused.

Usage: run_modules.py [--build build/modules] [--sanitize]      needs clang, lld, and pip packages unicorn, lz4
"""
import argparse
import os
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LAS = os.path.join(ROOT, 'reference', 'LASRecomp')
sys.dont_write_bytecode = True
sys.path[:0] = [os.path.join(ROOT, 'tests', 'support'), os.path.join(ROOT, 'recompiler')]
import generate  # noqa: E402
from elf2nso import convert, to_nro  # noqa: E402
from nso_image import open_module  # noqa: E402

HOST_MIX, STACK = 0x6FFF000000, 0x6FE0000000
JOBS = [(k, s, n) for k, n in (('t_cross', 400), ('t_pointers', 2000), ('t_pair', 600), ('t_threaded', 5000), ('t_started', 1), ('t_odd_return', 3), ('t_odd_jump', 40))
        for s in (1, 7, 123456789, 0xFFFFFFFF)]


def sh(*cmd):
    subprocess.run([str(c) for c in cmd], check=True)


def guest(build, name, *extra):
    out = os.path.join(build, name + '.so')
    sh('clang', '--target=aarch64-linux-gnu', '-mcpu=cortex-a57', '-mno-outline-atomics', '-O2', '-fPIC', '-shared', '-ffreestanding',
       '-nostdlib', '-fvisibility=hidden', '-w', '-fno-asynchronous-unwind-tables', '-fno-unwind-tables', '-fuse-ld=lld',
       '-Wl,--hash-style=gnu,--pack-dyn-relocs=relr,-z,separate-loadable-segments,-z,max-page-size=0x1000', *extra, os.path.join(HERE, name + '.c'), '-o', out)
    with open(out, 'rb') as f:
        return f.read()


def emulate(paths, layout):
    """The same calls on the original code; its linking is done here, apart from the loader under test."""
    import unicorn as uc
    from unicorn import arm64_const as A
    mu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
    mu.ctl_set_cpu_model(A.UC_CPU_ARM64_A57)
    mods = []
    for path, row in zip(paths, layout):
        with open(path, 'rb') as f:
            mods.append((open_module(f.read()), row['base']))
    names = {'host_mix': HOST_MIX}
    for n, base in mods:
        for s in n.exports():
            names.setdefault(s[0], base + s[3])
    for n, base in mods:
        mu.mem_map(base, n.size + 0xFFF & ~0xFFF)
        mu.mem_write(base, bytes(n.image))
        for at in n.relr:
            mu.mem_write(base + at, struct.pack('<Q', base + n.u64(at)))
        for at, typ, sym, add in n.relocs:
            v = base + add if typ == 1027 else names.get(n.syms[sym][0], 0) and names[n.syms[sym][0]] + add
            mu.mem_write(base + at, struct.pack('<Q', v))
    mu.mem_map(HOST_MIX, 0x1000)
    mu.mem_write(HOST_MIX, struct.pack('<3I', 0xCA010000, 0x91015400, 0xD65F03C0))  # eor x0, x0, x1; add x0, x0, #0x55; ret
    mu.mem_map(STACK - 0x100000, 0x101000)
    mu.reg_write(A.UC_ARM64_REG_CPACR_EL1, 0x300000)

    def call(fn, a, b):
        for r, v in ((A.UC_ARM64_REG_SP, STACK - 256), (A.UC_ARM64_REG_X30, STACK), (A.UC_ARM64_REG_X0, a), (A.UC_ARM64_REG_X1, b)):
            mu.reg_write(r, v)
        mu.emu_start(fn, STACK)
        return mu.reg_read(A.UC_ARM64_REG_X0)
    for n, base in reversed(mods):
        at, size = n.dyn.get(25, 0), n.dyn.get(27, 0)
        for i in range(size // 8):
            call(struct.unpack('<Q', mu.mem_read(base + at + i * 8, 8))[0], 0, 0)
    return [call(names[k], s, c) for k, s, c in JOBS]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--build', default=os.path.join(ROOT, 'build', 'modules'))
    ap.add_argument('--sanitize', action='store_true', help='build the loader with the undefined behaviour sanitizer (the address sanitizer keeps its own data where the modules go)')
    a = ap.parse_args()
    b = os.path.abspath(a.build)
    os.makedirs(b, exist_ok=True)
    p = lambda *x: os.path.join(b, *x)
    files = {'main': convert(guest(b, 'two_main'), compress=True), 'renderer': to_nro(convert(guest(b, 'two_renderer', '-Wl,-soname,two_renderer.nrs')))}
    paths = [p('main.nso'), p('renderer.nro')]
    for path, data in zip(paths, files.values()):
        with open(path, 'wb') as f:
            f.write(data)
        n = open_module(data)
        if n.fde_ranges() or not n.relr or any(r[1] == 1027 for r in n.relocs):
            sys.exit(f'{path}: not the shape this test is for')
    layout = generate.generate(p('gen'), list(zip(files, paths)), 2)
    if sum(m['stats'].get('unsupported', 0) for m in layout):
        sys.exit('instructions were not translated')
    if not layout[1]['stats'].get('tables_exact') or [m['stats'].get('br_all_labels', 0) for m in layout] != [1, 0]:
        sys.exit(f"jump tables were not resolved: {[m['stats'] for m in layout]}")

    sources = [p('gen', x) for x in sorted(os.listdir(p('gen'))) if x.endswith('.c')]
    inc = ['-I', os.path.join(ROOT, 'runtime', 'include'), '-I', os.path.join(ROOT, 'runtime', 'loader'), '-I', os.path.join(LAS, 'runtime')]
    san = ['-fsanitize=undefined', '-fsanitize-trap=undefined'] if a.sanitize else []
    jobs = [['clang', '-O1', '-fno-strict-aliasing', '-w', '-march=x86-64-v3', '-mllvm', '-disable-licm-promotion', *inc, '-c', s, '-o', s[:-1] + 'o']
            for s in sources]
    cpp = [os.path.join(HERE, 'run_modules.cpp'), os.path.join(ROOT, 'runtime', 'loader', 'module_loader.cpp')]
    jobs += [['clang++', '-std=c++20', '-O2', '-g', '-Wall', '-Wextra', '-march=x86-64-v3', *san, *inc,
              '-c', s, '-o', p(os.path.basename(s) + '.o')] for s in cpp]
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(lambda c: sh(*c), jobs))
    sh('clang++', *san, *(j[-1] for j in jobs), '-o', p('host'))

    def run(x, y):
        r = subprocess.run([p('host'), x, y], input=''.join(f'{k} {s} {c}\n' for k, s, c in JOBS), capture_output=True, text=True)
        return r.returncode, r.stdout, r.stderr

    code, out, err = run(*paths)
    if code:
        sys.exit(f'stopped with {code}: {out[-300:]}{err[-1500:]}')
    got, want = [int(x, 16) for x in out.split()], emulate(paths, layout)
    bad = [j for j, g, w in zip(JOBS, got, want) if g != w]
    for j in bad:
        print('FAIL', *j)
    print(f'{len(JOBS) - len(bad)} of {len(JOBS)} results equal to the emulated Cortex-A57 (two modules, '
          f"{sum(len(open_module(d).relr) for d in files.values())} packed relocations, {sum(m['functions'] for m in layout)} functions)")

    # Files that must be refused, each with a reason and without a crash
    def variant(k, change):
        d = bytearray(files[k])
        new = change(d)
        d = d if new is None else new
        path = p(f'bad_{k}')
        with open(path, 'wb') as f:
            f.write(d)
        return run(path, paths[1]) if k == 'main' else run(paths[0], path)

    def poke(at, v):
        return lambda d: struct.pack_into('<I', d, at, v)
    refused = {
        'other build': ('main', poke(0x40, 0), 'but the translated code was made from'), 'cut short': ('main', lambda d: d[:len(d) // 2], 'truncated'),
        'header only': ('main', lambda d: d[:0x30], 'truncated'), 'not a module': ('main', lambda d: b'junk' * 100, 'not an NSO or NRO'),
        'empty': ('main', lambda d: bytearray(b''), 'not an NSO or NRO'), 'damaged data': ('main', poke(0x18, 0x7000), 'damaged LZ4'),
        'header pointer': ('renderer', poke(4, 0x7FFFFFF0), 'outside the module'), 'no header': ('renderer', poke(4, 0x80), 'MOD0')}
    failed = len(bad)
    for what, (k, change, reason) in refused.items():
        code, out, err = variant(k, change)
        ok = code == 2 and reason in out
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} refused: {what}: {out.strip()[:110] or err[-300:]}")
    for path in paths:
        r = subprocess.run([p('host'), '--damage', path, '3000'], capture_output=True, text=True)
        failed += r.returncode != 0
        print(f"{'ok  ' if not r.returncode else 'FAIL'} {os.path.basename(path)}: {r.stdout.strip() or f'stopped with {r.returncode}'} {r.stderr[-300:]}")
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
