"""End-to-end check of static recompilation on this host, with our own guest code (no game files).

kernels.c -> AArch64 (Cortex-A57) shared object -> NSO -> LASRecomp's gen.py -> C -> x86-64 -> run, against
  - the original AArch64 code on Unicorn's emulated Cortex-A57 (digests must be equal), and
  - the same source compiled natively for the host (how much slower recompiled code is).

Usage: run_e2e.py [--build build/e2e] [--relr] [--opt O1]     needs clang, lld, and pip packages unicorn, lz4
"""
import argparse
import ctypes
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LAS = os.path.join(ROOT, 'reference', 'LASRecomp')
sys.dont_write_bytecode = True
sys.path[:0] = [os.path.join(ROOT, 'tools', 'analysis'), os.path.join(ROOT, 'tests', 'support')]
from elf2nso import convert  # noqa: E402
from nso_image import NsoImage  # noqa: E402

BASE = 0x7000000000
STACK_TOP = BASE + 0x10000000
KERNELS = {  # name: iterations for the check, for timing
    'k_integer': (400, 20_000_000), 'k_switch': (3000, 40_000_000), 'k_virtual': (3000, 60_000_000),
    'k_skinning': (12, 400_000), 'k_physics': (2000, 8_000_000), 'k_sort': (1, 600), 'k_atomics': (500, 8_000_000)}
SEEDS = (1, 7, 123456789, 0xFFFFFFFF)


def sh(*cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True, **kw)


def relative_relocs(n):
    out = [(at, add) for at, typ, _s, add in n.relocs if typ == 1027]
    out += [(at, n.u64(at)) for at in n.relr]
    # symbols the module both defines and refers to
    out += [(at, n.syms[s][3] + add) for at, typ, s, add in n.relocs if typ in (257, 1025, 1026) and n.syms[s][2]]
    return out


class Emulator:
    def __init__(self, n):
        import unicorn as uc
        from unicorn import arm64_const as A
        self.A = A
        self.mu = mu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        mu.ctl_set_cpu_model(A.UC_CPU_ARM64_A57)
        mu.mem_map(BASE, (n.size + 0xFFFF) & ~0xFFFF)
        mu.mem_write(BASE, bytes(n.image))
        for at, val in relative_relocs(n):
            mu.mem_write(BASE + at, struct.pack('<Q', BASE + val))
        mu.mem_map(STACK_TOP - 0x100000, 0x110000)
        mu.reg_write(A.UC_ARM64_REG_CPACR_EL1, 0x300000)

    def call(self, fn, seed, n):
        A, mu = self.A, self.mu
        stop = STACK_TOP + 0x1000
        mu.reg_write(A.UC_ARM64_REG_SP, STACK_TOP - 256)
        mu.reg_write(A.UC_ARM64_REG_X30, stop)
        mu.reg_write(A.UC_ARM64_REG_X0, seed)
        mu.reg_write(A.UC_ARM64_REG_X1, n)
        mu.emu_start(BASE + fn, stop)
        return mu.reg_read(A.UC_ARM64_REG_X0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--build', default=os.path.join(ROOT, 'build', 'e2e'))
    ap.add_argument('--relr', action='store_true', help='link the guest with packed relative relocations')
    ap.add_argument('--opt', default='O1', help='optimisation of the generated C (LASRecomp uses O1)')
    ap.add_argument('--no-timing', action='store_true')
    a = ap.parse_args()
    b = os.path.abspath(a.build)
    os.makedirs(os.path.join(b, 'gen'), exist_ok=True)
    p = lambda *x: os.path.join(b, *x)
    src = os.path.join(HERE, 'kernels.c')
    sh('clang', '--target=aarch64-linux-gnu', '-mcpu=cortex-a57', '-mno-outline-atomics', '-O2', '-fPIC', '-shared',
       '-ffreestanding', '-fno-math-errno', '-nostdlib', '-fvisibility=hidden', '-fasynchronous-unwind-tables', '-fuse-ld=lld',
       '-Wl,-z,defs,--hash-style=both,--eh-frame-hdr' + (',--pack-dyn-relocs=relr' if a.relr else ''), src, '-o', p('guest.so'))
    with open(p('guest.so'), 'rb') as f:
        nso = convert(f.read())
    with open(p('guest.nso'), 'wb') as f:
        f.write(nso)
    n = NsoImage(nso)
    if n.imports():
        sys.exit(f'the guest program has unresolved imports: {[s[0] for s in n.imports()]}')
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
    sh(sys.executable, os.path.join(LAS, 'tools', 'gen.py'), 'guest', p('guest.nso'), hex(BASE), p('gen'), '--simd', 'c',
       env=env, stderr=open(p('gen.log'), 'w'))
    with open(p('gen.log')) as f:
        log = f.read()
    if "'jumptables'" not in log:
        sys.exit('k_switch has no jump table: the test no longer covers them')
    gen = [p('gen', x) for x in sorted(os.listdir(p('gen'))) if x.endswith('.c')]
    sh('clang', '-' + a.opt, '-fno-strict-aliasing', '-w', '-march=x86-64-v3', '-mllvm', '-disable-licm-promotion',
       '-I', os.path.join(LAS, 'runtime'), *gen, os.path.join(HERE, 'harness.c'), '-o', p('harness'))
    sh('clang', '-O2', '-march=x86-64-v3', '-shared', '-fPIC', '-ffreestanding', '-fno-math-errno',
       '-fvisibility=hidden', src, '-o', p('native.so'))
    with open(p('image.bin'), 'wb') as f:
        f.write(n.image)
    with open(p('relocs.bin'), 'wb') as f:
        for at, val in relative_relocs(n):
            f.write(struct.pack('<QQ', at, val))
    addr = {s[0]: s[3] for s in n.exports()}

    def run(jobs):
        text = ''.join(f'{addr[k]:x} {s} {c}\n' for k, s, c in jobs)
        r = subprocess.run([p('harness'), p('image.bin'), p('relocs.bin')], input=text, capture_output=True, text=True)
        if r.returncode:
            sys.exit(f'recompiled code stopped (exit {r.returncode}): {r.stdout[-300:]}')
        return [(int(x.split()[0], 16), float(x.split()[1])) for x in r.stdout.splitlines()]

    jobs = [(k, s, c) for k, (c, _t) in KERNELS.items() for s in SEEDS]
    emu, got, failed = Emulator(n), run(jobs), 0
    for (k, s, c), (r, _t) in zip(jobs, got):
        want = emu.call(addr[k], s, c)
        if want != r:
            failed += 1
            print(f'FAIL {k} seed {s}: {r:016x}, emulator says {want:016x}')
    print(f'{len(jobs) - failed} of {len(jobs)} results equal to the emulated Cortex-A57'
          f' ({len(n.relocs)} RELA, {len(n.relr)} RELR relocations)')
    if not a.no_timing and not failed:
        lib = ctypes.CDLL(p('native.so'))
        import time
        for k, (_c, big) in KERNELS.items():
            fn = getattr(lib, k)
            fn.restype, fn.argtypes = ctypes.c_uint64, [ctypes.c_uint64] * 2
            nat = min((lambda t: (fn(7, big), time.perf_counter() - t)[1])(time.perf_counter()) for _ in range(3))
            rec = min(t for _r, t in run([(k, 7, big)] * 3))
            print(f'{k:12} native {nat * 1000:7.1f} ms   recompiled {rec * 1000:7.1f} ms   x{rec / nat:.2f}')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
