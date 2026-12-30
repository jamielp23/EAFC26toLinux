#!/usr/bin/env python3
"""Recompiles a game's modules and checks the result against an emulated Cortex-A57, on x86-64 Linux with AVX2.

  1. translate the modules to C (recompiler/generate.py)      3. load and link the modules with the project's loader
  2. compile that                                             4. run a sample of functions both ways and compare

It does not start the game. Step 4 calls single functions with made-up arguments. Most need more than that, and stop in the
emulator too; the rest must give the same registers and the same memory. Each step picks up where an earlier run ended.

Usage: run_game.py <folder with main, sdk and the .nro>  [--sample 20000] [--jobs N] [--out generated/<folder's name>]
       run_game.py name=file [name=file ...] --out <folder>
Needs clang, lld and the Python packages lz4, capstone and unicorn. Everything in the output folder is made from the game's code and
must not be shared, except report.json: that holds counts, addresses and register values.
"""
import argparse
import json
import multiprocessing
import os
import platform
import random
import re
import resource
import shutil
import struct
import subprocess
import sys
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LAS = os.path.join(ROOT, 'reference', 'LASRecomp')
sys.dont_write_bytecode = True
sys.path[:0] = [os.path.join(ROOT, 'recompiler'), os.path.join(ROOT, 'tools', 'analysis')]

CFLAGS = ['-O1', '-fno-strict-aliasing', '-w', '-march=x86-64-v3', '-mllvm', '-disable-licm-promotion']
# clang 18 goes through a function of 10,000 blocks and more in a way of its own (CodeGenPrepare's FreshBBs), and there it puts the calculation of an address
# behind the code that uses it. The register or the place on the stack then holds whatever was there before, and the program crashes or writes
# somewhere. Smaller functions come out the same with or without this, so it is not part of CFLAGS: that would compile all files again.
HUGE = ['-mllvm', '-cgpp-huge-func=1000000000']
HUGE_BYTES = 40000  # of machine code: 10,000 blocks do not fit into less
HUGE_JUMPS = 2500  # in the machine code: in a function of 24,900 such blocks, 12,800 are left
INCLUDE = [os.path.join(ROOT, 'runtime', 'include'), os.path.join(ROOT, 'runtime', 'loader'), os.path.join(LAS, 'runtime')]
# Kept in step with compare.cpp.
SCRATCH, SCRATCH_SIZE, STACK, STACK_SIZE = 0x6FD0000000, 0x4000, 0x6FE0000000, 0x40000
RETURN = STACK + 0x1000
STEPS = 50000  # instructions a function may take in the emulator
SIGNALS = {4: 'illegal instruction', 6: 'abort', 8: 'division fault', 11: 'memory fault', 14: 'took over 20 s'}


def say(*a):
    print(*a, flush=True)


# ---- before the start

def find_modules(folder):
    found = {}
    for base, _dirs, files in os.walk(folder):
        for f in files:
            name = f if f in ('main', 'sdk') else 'renderer' if f.endswith('.nro') and not f.startswith('._') else None
            if name:
                found.setdefault(name, []).append(os.path.join(base, f))
    for name, what in (('main', 'main'), ('sdk', 'sdk'), ('renderer', 'a .nro file')):
        n = len(found.get(name, []))
        if n != 1:
            sys.exit(f'{folder}: {what} is missing' if not n else f'{folder}: more than one {what}: ' + ', '.join(found[name]))
    return [(n, found[n][0]) for n in ('main', 'sdk', 'renderer')]


def memory_gb():
    with open('/proc/meminfo') as f:
        return int(re.search(r'MemAvailable:\s+(\d+)', f.read()).group(1)) / 1e6


def peak_gb(who):
    return resource.getrusage(who).ru_maxrss / 1e6  # (of the children: the largest one)


def check_machine(out, bytes_in):
    problems = []
    if platform.system() != 'Linux' or platform.machine() != 'x86_64':
        sys.exit('This needs x86-64 Linux.')
    with open('/proc/cpuinfo') as f:
        flags = set(re.search(r'^flags\s*:(.*)$', f.read(), re.M).group(1).split())
    if not {'avx2', 'bmi2', 'fma', 'cx16'} <= flags:
        problems.append('the processor lacks AVX2, BMI2, FMA or CMPXCHG16B')
    for tool in ('clang', 'clang++', 'ld.lld'):
        if not shutil.which(tool):
            problems.append(f'{tool} is not installed')
    need, free = bytes_in * 50 / 1e9 + 1, shutil.disk_usage(out).free / 1e9
    done = any(f.endswith('.o') for f in os.listdir(out))
    if free < need and not done:
        problems.append(f'{free:.0f} GB free on the disk, about {need:.0f} GB needed')
    if problems:
        sys.exit('Cannot start: ' + '; '.join(problems))


# ---- compiling

def reason(r):
    """Why the compiler failed, in one line: names of compiler parts and addresses of functions, no generated code."""
    lines = r.stderr.splitlines()
    out = [f'stopped by signal {-r.returncode}' if r.returncode < 0 else f'ended with {r.returncode}']
    out += [re.sub(r'\S*/', '', x)[:200] for x in lines if 'error:' in x or 'Assertion' in x][:3]
    work = [re.sub(r'\S*/', '', x).strip()[:160] for x in lines if re.match(r'[1-9]\d*\.\s', x)]  # what it was working on
    out += work[-2:]
    places = re.findall(r'\(\S*/(\S+\+0x[0-9a-f]+)\)$', r.stderr, re.M)
    if places:
        out.append('at ' + ' '.join([x for x in places if not x.startswith('libc.')][3:9]))  # (the first three print this)
    frames = [m.group(1) for m in (re.match(r'\s*#?\d+ .*?((?:llvm|clang)::[\w:~]+)', x) for x in lines) if m]
    frames = [f for f in frames if not f.startswith('llvm::sys::')]
    if frames:
        out.append(f'{len(frames)} calls deep, innermost ' + ' < '.join(dict.fromkeys(frames[:40]))[:400])
    return '; '.join(out)


def huge(folder, jobs):
    """Compiles the C files again whose objects have such big functions, or show the fault. Returns lines for the report: how many, and which functions had
    been wrong. unset_slots.cpp looks for that in the machine code, before and after. Whatever goes wrong here, the start goes on."""
    seen = os.path.join(folder, 'huge.json')
    try:
        with open(seen) as f:
            known = json.load(f)
    except (OSError, ValueError):
        known = {}
    objects = [os.path.join(folder, f) for f in sorted(os.listdir(folder)) if re.fullmatch(r'\w+_\d+\.c\.o', f)]
    objects = [o for o in objects if known.get(os.path.basename(o)) != os.path.getmtime(o)]
    if not objects:
        return []
    out = []

    def note(o, what):
        if len(out) < 100:
            out.append(f'[compiler] {os.path.basename(o)[:-4] if o else ""}: {what}')
    checker = os.path.join(folder, 'unset_slots')
    r = subprocess.run(['clang++', '-std=c++20', '-O2', os.path.join(HERE, 'unset_slots.cpp'), '-o', checker], capture_output=True, text=True)
    if r.returncode:
        return [f'[compiler] the check of the machine code does not compile: {reason(r)}']

    def biggest(o):
        text = subprocess.run(['nm', '-S', o], capture_output=True, text=True).stdout
        return max((int(p[1], 16) for p in (x.split() for x in text.splitlines()) if len(p) == 4 and p[2] in 'tT'), default=0)

    def check(o):
        """(reads of what nothing wrote, by function; the functions with many jumps), or None"""
        with subprocess.Popen(['objdump', '-d', '--no-show-raw-insn', o], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as p:
            try:
                r = subprocess.run([checker, str(HUGE_JUMPS)], stdin=p.stdout, capture_output=True, text=True, errors='replace', timeout=600)
            except subprocess.TimeoutExpired:
                r = None
            p.stdout.close()
        if r is None or r.returncode:
            note(o, 'the check of the machine code failed: ' + (f'{r.returncode} {r.stderr.strip()[-160:]}' if r else 'over 10 minutes'))
            return None
        lines = [x.split() for x in r.stdout.splitlines()]
        return Counter(x[0] for x in lines if x[0] != 'big'), [x[1] for x in lines if x[0] == 'big']
    inc = [x for d in INCLUDE for x in ('-I', d)]
    count, began = [0], time.time()

    def again(job):
        o, before = job
        how = HUGE
        try:
            subprocess.run(['clang', *CFLAGS, *HUGE, *inc, '-c', o[:-2], '-o', o + '.part'], check=True, capture_output=True, preexec_fn=more_stack, timeout=1800)
        except (subprocess.TimeoutExpired, subprocess.CalledProcessError):  # (without that step the code is a little longer, but right)
            how = ['-mllvm', '-disable-cgp']
            if subprocess.run(['clang', *CFLAGS, *how, *inc, '-c', o[:-2], '-o', o + '.part'], capture_output=True, preexec_fn=more_stack).returncode:
                note(o, 'does not compile again, left as it was')
                return
        after = check(o + '.part')
        os.replace(o + '.part', o)
        for f in sorted(set(before) | set(after[0] if after else ())):
            note(o, f'{f} had {before[f]} reads of a place on the stack that nothing wrote; now {after[0][f] if after else "not checked"} ({how[1]})')
        known[os.path.basename(o)] = os.path.getmtime(o)
        count[0] += 1
        say(f'  {count[0]} of {len(wrong)} compiled, {(time.time() - began) / 60:.0f} min so far')
    with ThreadPoolExecutor(jobs) as pool:
        big = [o for o, n in zip(objects, pool.map(biggest, objects)) if n >= HUGE_BYTES]
        if big:
            say(f'  Checking the machine code of {len(big)} files with big functions')
        looked = dict(zip(big, pool.map(check, big)))
        # (One that cannot be checked is compiled again only if it is big enough for certain.)
        wrong = [(o, found[0] if found else Counter()) for o, found in looked.items() if (found and any(found)) or (not found and biggest(o) >= 10 * HUGE_BYTES)]
        wrong.sort(key=lambda x: os.path.getsize(x[0]), reverse=True)
        if wrong:
            say(f'  Compiling {len(wrong)} files with very big functions again: clang makes mistakes there without an option (this can take some minutes)')
        began = time.time()
        list(pool.map(again, wrong))
    names = [f for found in looked.values() if found for f in found[1]]
    known |= {os.path.basename(o): os.path.getmtime(o) for o in objects if o not in {x[0] for x in wrong}}
    with open(seen, 'w') as f:
        json.dump(known, f)
    return [f'[compiler] {len(objects)} files looked at, {len(big)} with functions of {HUGE_BYTES} bytes and more, {len(names)} functions with {HUGE_JUMPS} jumps and more; '
            f'{count[0]} of {len(wrong)} files compiled again in {(time.time() - began) / 60:.0f} min', '[compiler] those functions: ' + ' '.join(names[:40]), *out]


# What is tried, in this order, for a file that failed. The report says which one worked: that tells the cause.
REMEDIES = [('alone, 1 GB of stack', []), ('without optimisation', ['-O0'])]


def more_stack():
    hard = resource.getrlimit(resource.RLIMIT_STACK)[1]
    want = 1 << 30
    resource.setrlimit(resource.RLIMIT_STACK, (want if hard == resource.RLIM_INFINITY else min(want, hard), hard))


def stand_in(c, inc):
    with open(c) as f:
        names = re.findall(r'^.*\bvoid (f_([0-9a-f]+))\(Cpu \*c\) \{', f.read(), re.M)
    text = '#include "cpu.h"\n' + ''.join(f'void {n}(Cpu *c) {{ rt_udf(c, 0x{a}ull); }}\n' for n, a in names)
    subprocess.run(['clang', '-x', 'c', *CFLAGS, *inc, '-c', '-', '-o', c + '.stand-in.o'], input=text, text=True, check=True)
    return c + '.stand-in.o'


def compile_all(folder, jobs, names, extra):
    """Compiles what is out of date. A file that does not compile is replaced by one whose functions stop the program when they
    are called, so that all others can still be checked. Returns (objects, number compiled, processor seconds, failures, remedies)."""
    # Another compiler or other flags: everything is out of date.
    stamp = os.path.join(folder, 'compiler.txt')
    now = subprocess.run(['clang', '--version'], capture_output=True, text=True).stdout.split('\n')[0] + ' ' + ' '.join(CFLAGS)
    try:
        with open(stamp) as f:
            same = f.read() == now
    except OSError:
        same = False
    headers = [os.path.join(d, f) for d in (INCLUDE[0], INCLUDE[2]) for f in os.listdir(d) if f.endswith('.h')]
    newest = max(os.path.getmtime(h) for h in headers)
    inc = [x for d in INCLUDE for x in ('-I', d)] + ['-fno-caret-diagnostics', '-fno-crash-diagnostics']  # (messages without the code they are about)
    todo, objects = [], []
    for c in [os.path.join(folder, f) for f in os.listdir(folder) if f.endswith('.c')] + extra:
        o = os.path.join(folder, os.path.basename(c)) + '.o'
        objects.append(o)
        cmd = ['clang++', '-std=c++20', '-O2', '-march=x86-64-v3'] if c.endswith('.cpp') else ['clang', *CFLAGS, *HUGE]
        if not same or c in extra or not os.path.exists(o) or os.path.getmtime(o) <= max(newest, os.path.getmtime(c)):
            todo.append((os.path.getsize(c), [*cmd, *inc, '-c', c, '-o', o + '.part'], o))
    if not same:
        for o in objects:
            if os.path.exists(o):
                os.remove(o)
        with open(stamp, 'w') as f:
            f.write(now)
    todo.sort(reverse=True)  # the big ones first, so that none is left over at the end
    total, done, failed, first, again, t0, shown = sum(t[0] for t in todo), 0, {}, {}, [], time.time(), 0

    def one(job, **options):
        size, cmd, o = job
        r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', **options)
        if r.returncode == 0:
            os.replace(o + '.part', o)
        return size, o, r
    before = os.times()
    with ThreadPoolExecutor(jobs) as pool:
        for i, f in enumerate(as_completed([pool.submit(one, t) for t in todo]), 1):
            size, o, r = f.result()
            done += size
            if r.returncode:
                again.append((size, next(t[1] for t in todo if t[2] == o), o))
                first[os.path.basename(o)[:-2]] = reason(r)
                say(f'  {os.path.basename(o)[:-2]} failed, to be tried again at the end: {reason(r)}')
                if len(again) >= 30 and len(again) == i:  # nothing works: something is wrong with the machine, not with a file
                    pool.shutdown(cancel_futures=True)
                    sys.exit('No file compiles: ' + reason(r))
            t = time.time() - t0
            if t - shown > 15:
                shown = t
                say(f'  {i} of {len(todo)} files, {done / total:.0%}, {t / 60:.0f} min so far, about {t * (total - done) / done / 60:.0f} min left')
    if again:
        say(f'  trying {len(again)} files again, one at a time, in other ways')
    remedies = {}
    for size, cmd, o in again:
        name = os.path.basename(o)[:-2]
        for remedy, flags in REMEDIES:
            r = one((size, [*cmd, *flags], o), preexec_fn=more_stack)[2]
            if r.returncode == 0:
                say(f'  {name} compiled: {remedy}')
                remedies[name] = {'first': first[name], 'worked': remedy}
                break
        else:
            failed[name] = f'{first[name]}; last attempt: {reason(r)}'
            say(f'  {name} does not compile: {failed[name]}')
            if not name.startswith(tuple(f'{m}_' for m in names)) or name.endswith('_table.c'):
                sys.exit('The program cannot do without that file.')
            objects[objects.index(o)] = stand_in(o[:-2], inc)
    after = os.times()
    return objects, len(todo), round(after.children_user + after.children_system - before.children_user - before.children_system), failed, remedies


# ---- the original on an emulated processor

def make_states():
    """Starting states: registers and scratch memory full of pointers into that memory, small numbers and floats."""
    rng, states = random.Random(26), []
    pointer = lambda: SCRATCH + rng.randrange(0, SCRATCH_SIZE - 0x800, 16)
    small = lambda: rng.randrange(17)
    for kind in range(4):
        words = []
        for _ in range(SCRATCH_SIZE // 8):
            r = rng.random()
            words.append(pointer() if r < 0.45 else small() if r < 0.75 else 0 if r < 0.85
                         else struct.unpack('<Q', struct.pack('<2f', rng.uniform(-9, 9), rng.uniform(-9, 9)))[0] if r < 0.95
                         else struct.unpack('<Q', struct.pack('<d', rng.uniform(-99, 99)))[0])
        x = [0x1111111111111111 * (i % 15 + 1) for i in range(31)]
        for i in range(8):
            x[i] = (pointer() if kind == 0 or kind == 1 and i in (0, 1, 3) or kind == 2 and i == 0
                    else rng.getrandbits(64) if kind == 3 else small())
        x[8], x[29], x[30] = pointer(), 0, RETURN
        v = [struct.pack('<4f', *(rng.uniform(-4, 4) for _ in range(4))) if kind != 2 else struct.pack('<2d', rng.uniform(-4, 4), rng.uniform(-4, 4))
             for _ in range(32)]
        states.append((x, STACK - 0x400, v, struct.pack(f'<{len(words)}Q', *words)))
    return states


def pack_regs(x, sp, v):
    return struct.pack('<31QQ', *x, sp) + b''.join(v)


class Original:
    """The modules as the console would have them, linked here, apart from the loader under test."""

    def __init__(self, paths, layout):
        import unicorn as uc
        from unicorn import arm64_const as A
        from nso_image import open_module
        self.uc, self.A = uc, A
        mu = self.mu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        mu.ctl_set_cpu_model(A.UC_CPU_ARM64_A57)
        mods, names = [], {}
        for path, row in zip(paths, layout):
            with open(path, 'rb') as f:
                n = open_module(f.read())
            mods.append((n, row['base']))
            for s in n.exports():
                names.setdefault(s[0], row['base'] + s[3])
        self.images = []
        for n, base in mods:
            b = bytearray(n.image) + bytes(-len(n.image) % 0x1000)
            for at in n.relr:
                struct.pack_into('<Q', b, at, base + n.u64(at))
            for at, typ, sym, add in n.relocs:
                if typ == 1027:
                    struct.pack_into('<Q', b, at, base + add)
                elif typ in (257, 1025, 1026):
                    s = n.syms[sym]
                    v = base + s[3] if s[2] else names.get(s[0], 0)
                    struct.pack_into('<Q', b, at, v + add if v else 0)
            mu.mem_map(base, len(b))
            mu.mem_write(base, bytes(b))
            data, data_size = n.segments['data']
            for off, size in (n.segments['text'], n.segments['rodata']):  # not writable, as after the loader
                end = off + size + 0xFFF & ~0xFFF
                if size and not off % 0x1000 and not (data < end and data + data_size > off):
                    mu.mem_protect(base + off, end - off, uc.UC_PROT_READ | uc.UC_PROT_EXEC)
            self.images.append((base, base + len(b), bytes(b)))
        mu.mem_map(SCRATCH, SCRATCH_SIZE)
        mu.mem_map(STACK - STACK_SIZE, STACK_SIZE + 0x2000)
        mu.reg_write(A.UC_ARM64_REG_CPACR_EL1, 0x300000)
        self.x = [getattr(A, f'UC_ARM64_REG_X{i}') for i in range(31)]
        self.v = [getattr(A, f'UC_ARM64_REG_Q{i}') for i in range(32)]
        self.log, self.stop = {}, None
        mu.hook_add(uc.UC_HOOK_MEM_WRITE, self._write)
        mu.hook_add(uc.UC_HOOK_INTR, self._trap)
        self.states = make_states()
        self.blocks, self.covered = set(), set()  # (start, size) of the code run: in this run, and in all comparable runs
        mu.hook_add(uc.UC_HOOK_BLOCK, lambda _mu, at, size, _u: self.blocks.add((at, size)))

    def _write(self, _mu, _type, at, size, _value, _user):
        if not STACK - STACK_SIZE <= at < STACK + 0x2000:
            self.log[at, size] = 1

    def _trap(self, mu, _n, _user):
        self.stop = 'makes a system call or traps'
        mu.emu_stop()

    def original(self, at, size):
        for lo, hi, b in self.images:
            if lo <= at < hi:
                return b[at - lo:at - lo + size]
        return None

    def run(self, entry, k):
        """The job for compare.cpp, or the reason why there is none."""
        mu, A = self.mu, self.A
        x, sp, v, scratch = self.states[k]
        mu.mem_write(SCRATCH, scratch)
        mu.mem_write(STACK - STACK_SIZE, bytes(STACK_SIZE + 0x2000))
        for r, val in zip(self.x, x):
            mu.reg_write(r, val)
        for r, val in zip(self.v, v):
            mu.reg_write(r, int.from_bytes(val, 'little'))
        for r, val in ((A.UC_ARM64_REG_SP, sp), (A.UC_ARM64_REG_NZCV, 0), (A.UC_ARM64_REG_FPCR, 0), (A.UC_ARM64_REG_FPSR, 0)):
            mu.reg_write(r, val)
        self.log, self.stop = {}, None
        self.blocks.clear()
        try:
            mu.emu_start(entry, RETURN, count=STEPS)
            if not self.stop and mu.reg_read(A.UC_ARM64_REG_PC) != RETURN:
                self.stop = f'runs for more than {STEPS} instructions'
        except self.uc.UcError:
            self.stop = self.stop or 'needs real arguments (memory fault)'
        try:
            if self.stop:
                return self.stop
            self.covered |= self.blocks
            regs = pack_regs([mu.reg_read(r) for r in self.x], mu.reg_read(A.UC_ARM64_REG_SP), [mu.reg_read(r).to_bytes(16, 'little') for r in self.v])
            writes = b''.join(struct.pack('<2Q', a, n) + bytes(mu.mem_read(a, n)) for a, n in self.log)
            return struct.pack('<QII', entry, k, len(self.log)) + regs + writes
        finally:
            for a, n in self.log:
                b = self.original(a, n)
                if b:
                    mu.mem_write(a, b)

    def instructions(self, entry, k):
        """Words of the instructions that a run goes through, to explain a difference."""
        seen = set()
        h = self.mu.hook_add(self.uc.UC_HOOK_CODE, lambda mu, at, _n, _u: seen.add(at))
        self.run(entry, k)
        self.mu.hook_del(h)
        return [struct.unpack('<I', self.original(a, 4))[0] for a in sorted(seen) if self.original(a, 4)]


def reads_clock(words):
    return any(w & 0xFFFFFF00 == 0xD53BE000 for w in words)


_original = None  # made once: the processes share its memory


def _emulate(entries):
    jobs, skipped = [], Counter()
    _original.covered.clear()
    for e in entries:
        got = [_original.run(e, k) for k in range(len(_original.states))]
        jobs += [j for j in got if isinstance(j, bytes)]
        if not any(isinstance(j, bytes) for j in got):
            skipped[got[0]] += 1
    return jobs, skipped, {a for at, size in _original.covered for a in range(at, at + size, 4)}


def compare(host, paths, layout, folder, sample, jobs):
    global _original
    _original = Original(paths, layout)
    entries = []
    for m in layout:
        with open(os.path.join(folder, m['name'] + '_table.c')) as f:
            entries += [int(a, 16) for a in re.findall(r'^(0x[0-9a-f]+)', f.read(), re.M)]
    if sample < len(entries):
        entries = random.Random(26).sample(entries, sample)
    parts = [entries[i:i + 100] for i in range(0, len(entries), 100)]
    cases, skipped, covered, t0, shown = [], Counter(), set(), time.time(), 0
    with multiprocessing.get_context('fork').Pool(min(jobs, 8)) as pool:
        for i, (j, s, c) in enumerate(pool.imap(_emulate, parts), 1):
            cases += j
            skipped.update(s)
            covered |= c
            if time.time() - t0 - shown > 15:
                shown = time.time() - t0
                say(f'  emulator: {i * 100} of {len(entries)} functions')
    states = make_states()
    path = os.path.join(folder, 'cases.bin')
    with open(path, 'wb') as f:
        f.write(struct.pack('<2I', len(states), len(cases)))
        for x, sp, v, scratch in states:
            f.write(pack_regs(x, sp, v) + scratch)
        for c in cases:
            f.write(c)
    r = subprocess.run([host, path, *paths], capture_output=True, text=True, errors='replace')
    lines = r.stdout.splitlines()
    if r.returncode or len(lines) != len(cases):
        sys.exit(f'The comparison stopped with {r.returncode}: {(r.stdout[-300:] + r.stderr[-300:]).strip()}')
    failures, clock, equal = [], 0, 0
    for c, line in zip(cases, lines):
        text, _tab, code = line.rpartition('\t')
        if code == '0':
            equal += 1
            continue
        entry, state = struct.unpack_from('<QI', c)
        why = {'1': '', '3': 'no function was found at ', '4': 'stopped by '}.get(code)
        if code.startswith('signal'):
            why = 'crashed: ' + SIGNALS.get(int(code.split()[1]), code) + ' '
        words = []
        if len(failures) < 200:
            words = _original.instructions(entry, state)
            if reads_clock(words):
                clock += 1
                continue
        failures.append({'function': hex(entry), 'state': state, 'what': (why or '') + text, '_words': words})
    return {'functions_tried': len(entries), 'functions_compared': len({struct.unpack_from('<Q', c)[0] for c in cases}),
            'different_instructions_run': len(covered), 'functions_not_comparable': dict(skipped), 'runs': len(cases) - clock, 'runs_equal': equal, 'runs_that_read_the_clock': clock,
            'functions_that_differ': len({f['function'] for f in failures})}, failures


def mnemonics(failures):
    """Kinds of instruction that are in failing functions, most telling first: how many failures each is in."""
    import capstone
    cs = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    c = Counter()
    for f in failures:
        c.update({i.mnemonic for w in f.pop('_words') for i in cs.disasm(struct.pack('<I', w), 0)})
    return dict(c.most_common(40))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('modules', nargs='+', metavar='folder, or name=file')
    ap.add_argument('--out')
    ap.add_argument('--sample', type=int, default=20000, help='functions to try in step 4 (default 20000)')
    ap.add_argument('--jobs', type=int, help='files to compile at once (default: one per processor thread, less if memory is short)')
    a = ap.parse_args()
    if len(a.modules) == 1 and os.path.isdir(a.modules[0]):
        modules = find_modules(a.modules[0])
        out = a.out or os.path.join(ROOT, 'generated', os.path.basename(os.path.abspath(a.modules[0])))
    else:
        modules, out = [m.partition('=')[::2] for m in a.modules], a.out
        bad = [m for m in modules if not re.fullmatch(r'[a-z][a-z0-9_]*', m[0]) or not os.path.isfile(m[1])]
        if bad or not out:
            ap.error(f"not a folder, and not name=file with an existing file: {bad[0][0]}" if bad else 'name=file also needs --out')
    out = os.path.abspath(out)
    os.makedirs(out, exist_ok=True)
    check_machine(out, sum(os.path.getsize(p) for _n, p in modules))
    import generate
    jobs = a.jobs or max(1, min(os.cpu_count() or 1, int(memory_gb() / MEMORY_PER_JOB)))
    paths = [p for _n, p in modules]
    report = {'processor_threads': os.cpu_count(), 'jobs': jobs}

    def save():
        with open(os.path.join(out, 'report.json'), 'w') as f:
            json.dump(report, f, indent=1)

    say(f'1/4 Translating {", ".join(n for n, _p in modules)}')
    t = time.time()
    layout = report['modules'] = generate.generate(out, modules, min(jobs, 4), log=lambda s: say('  ' + s))
    report['translate_seconds'] = round(time.time() - t)
    report['translate_gb_at_most'] = round(peak_gb(resource.RUSAGE_SELF) + min(jobs, 4) * peak_gb(resource.RUSAGE_CHILDREN), 2)
    save()

    report['memory_gb_available'] = round(memory_gb(), 1)
    say(f'2/4 Compiling, {jobs} files at once. If you stop it, the same command goes on from there.')
    t = time.time()
    objects, compiled, cpu, failed, remedies = compile_all(out, jobs, [m[0] for m in modules], [os.path.join(HERE, 'compare.cpp'), os.path.join(ROOT, 'runtime', 'loader', 'module_loader.cpp')])
    report['compile'] = {'files': compiled, 'seconds': round(time.time() - t), 'processor_seconds': cpu, 'failed': failed, 'needed_a_remedy': remedies,
                         'largest_process_gb': round(peak_gb(resource.RUSAGE_CHILDREN), 2)}
    save()
    if failed:
        say(f'  {len(failed)} files do not compile; going on without them')
    host = os.path.join(out, 'compare')
    with open(host + '.rsp', 'w') as f:
        f.write('\n'.join(f'"{o}"' for o in objects))
    r = subprocess.run(['clang++', '-fuse-ld=lld', '@' + host + '.rsp', '-o', host], capture_output=True, text=True)
    if r.returncode:
        sys.exit('Linking failed: ' + r.stderr[:2000])
    report['program_mb'] = round(os.path.getsize(host) / 1e6)
    say(f"  done: {report['program_mb']} MB of program")

    say('3/4 Loading and linking the modules')
    r = subprocess.run([host, '-', *paths], capture_output=True, text=True)
    lines = [x.split(' ', 1) for x in r.stdout.splitlines()]
    report['load'] = {'result': 'ok' if not r.returncode else r.stdout.strip() or f'ended with {r.returncode}',
                      'unresolved': [v for k, v in lines if k == 'unresolved'], 'thread_local_descriptors': sum(k == 'tls' for k, _v in lines)}
    save()
    if r.returncode:
        sys.exit('  ' + report['load']['result'])
    say(f"  {len(layout)} modules loaded, {len(report['load']['unresolved'])} imports without a provider, "
        f"{report['load']['thread_local_descriptors']} thread-local descriptors not handled yet")

    say('4/4 Comparing functions with the original on an emulated Cortex-A57')
    result, failures = compare(host, paths, layout, out, a.sample, jobs)
    report['compare'] = result
    report['instructions_in_failing_functions'] = mnemonics(failures)
    report['failures'] = failures[:200]
    save()
    for f in failures[:10]:
        say(f"  DIFFERS {f['function']} (state {f['state']}): {f['what']}")
    say(f"  {result['functions_compared']} functions could be compared, in {result['runs']} runs: {result['runs_equal']} runs equal, "
        f"{result['functions_that_differ']} functions differ")
    say(f"Finished. The report: {os.path.join(out, 'report.json')}")
    sys.exit(1 if failures else 0)


MEMORY_PER_JOB = 0.8  # GB; most files need 0.2


if __name__ == '__main__':
    main()
