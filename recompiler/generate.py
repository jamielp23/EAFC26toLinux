"""Translate a set of Switch modules (NSO, NRO or AArch64 ELF) to C, one address layout for all of them.

Built on LASRecomp's lifter and function emitter (reference/LASRecomp/tools, MIT), used as they are. What differs:
  - any number of modules, each at its own address, with one table for the runtime (modules.c, modules.json);
  - packed relocations (DT_RELR) count as pointers to functions;
  - functions are found without frame descriptions, from the branch instructions alone, in little memory;
  - files are made in parts by several processes, so memory use grows with the input, not with the output;
  - jump tables are read from the code that uses them (jump_tables.py), so that most need no jump-to-anywhere fallback;
  - exclusive pairs (LDXP / STXP) are translated, and returns written as `br x30` are recognised;
  - a call of setjmp also marks the place in the translated program, so that longjmp can go back there,
    and such a function keeps its host frame until it returns;
  - nothing of LASRecomp's game (patches, hooks, randomizer) takes part.

Usage: generate.py <out folder> name=file [name=file ...] [--jobs N] [--base 0x7000000000]
Needs the packages lz4, capstone and unicorn (LASRecomp's modules import them). Each job takes about as much memory again.
"""
import argparse
import array
import bisect
import json
import multiprocessing
import os
import re
import sys
import time
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True  # (nothing is written into the reference tree)
sys.path[:0] = [os.path.join(ROOT, 'tools', 'analysis'), os.path.join(ROOT, 'reference', 'LASRecomp', 'tools')]
import gen  # noqa: E402
import jump_tables  # noqa: E402
import lifter  # noqa: E402
from lifter import Insn, Unsupported, X, W, XS, bits, set_reg, sext  # noqa: E402
from nso_image import open_module  # noqa: E402

gen.RANDO_CODE, gen.HOOKS, gen.PATCHES = {}, {}, {}
BASE, ALIGN = 0x7000000000, 0x200000
VERSION = '3'  # raised when the output changes for the same input: tests/game/start_game.py then translates again
SETJMP = {'setjmp', '_setjmp', 'sigsetjmp', '__sigsetjmp'}
FILE_TEXT, FILE_FUNCTIONS = 0xC000, 1500  # guest code and functions per C file, at most (one big function may exceed it)


class Lifter(lifter.Lifter):
    def ldst_excl(self, w, pc):
        size, o2, load, pair = bits(w, 30, 2), bits(w, 23, 1), bits(w, 22, 1), bits(w, 21, 1)
        if not pair or o2 or size < 2:
            return super().ldst_excl(w, pc)
        rs, rt2, addr, rt, n = bits(w, 16, 5), bits(w, 10, 5), XS(bits(w, 5, 5)), bits(w, 0, 5), 32 << (size - 2)
        if load:
            return Insn('op', f'{{ uint64_t a, b; ldxp{n}(c, {addr}, &a, &b); {set_reg(1, rt, "a")} {set_reg(1, rt2, "b")} }}')
        r = X if size == 3 else W
        return Insn('op', f'{{ uint32_t st = stxp{n}(c, {addr}, {r(rt)}, {r(rt2)}); {set_reg(0, rs, "st")} }}')


class Resolved(dict):
    """The jump tables of a function in which every one of them is known: emit_function asks `bool(tables)` whether every
    instruction needs a label, and none does."""

    def __bool__(self):
        return False


class Module(gen.Module):
    def __init__(self, name, path, base):
        with open(path, 'rb') as f:
            n = open_module(f.read())
        if n is None:
            raise SystemExit(f'{path}: not an NSO, NRO or ELF module')
        self.name, self.path, self.nso, self.base = name, path, n, base
        n.image.extend(bytes(-len(n.image) % 0x1000))
        off, size = n.segments['text']
        self.lo, self.hi = base + off, base + off + (size & ~3)
        self.words = n.words()
        self.lifter = Lifter(base, 'c')
        self.cache, self.stats, self.found_stats, self.tables, self.fallbacks = {}, Counter(), Counter(), {}, []
        self.untranslated = []
        self.missing = {}  # address of an instruction the lifter does not know: why
        self.setjmp = {f'f_{a:x}' for a in self.ways_to(SETJMP)}
        self.code = jump_tables.Code(self.words, self.lo, self.data)

    def data(self, a, size):
        off = a - self.base
        return bytes(self.nso.image[off:off + size]) if 0 <= off <= len(self.nso.image) - size else None

    def ways_to(self, names):
        """Addresses in this module where a call gets to one of these functions: its own, or the stub (adrp x16; ldr x17, [x16, #n]) of an import."""
        n, out = self.nso, set()
        slots = {self.base + at for at, _typ, sym, _add in n.relocs if sym and n.syms[sym][0] in names}
        for name, _info, defined, value, *_rest in n.syms:
            if name in names and defined:
                out.add(self.base + value)
        if slots:
            for i, w in enumerate(self.words[:-1]):
                if w & 0x9F00001F == 0x90000010 and self.words[i + 1] & 0xFFC003FF == 0xF9400211:
                    pc = self.lo + i * 4
                    page = (pc & ~0xFFF) + (sext((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21) << 12)
                    if page + (self.words[i + 1] >> 10 & 0xFFF) * 8 in slots:
                        out |= {pc, pc - 4} if i and self.words[i - 1] == 0xD503245F else {pc}  # (perhaps after `bti c`)
        return out

    def functions(self):
        """Every function start, sorted; fills self.tables. First what cannot be anything else: described, exported, pointed at
        from data, or called. Between those, jump tables are resolved. Then addresses formed in code, except the tables' own
        bases, and whatever a branch or a table reaches outside its function, until nothing new turns up. A start too many does
        no harm: the code before it runs on into it."""
        n, lo, hi, words = self.nso, self.lo, self.hi, self.words
        syms = [s for s in n.syms + getattr(n, 'static_syms', []) if s[2] and s[1] & 15 == 2]
        found = {self.base + a for a, _b in n.fde_ranges()} | {self.base + s[3] for s in syms} | {self.base + p for p in n.pointers()}
        for i in [i for i, w in enumerate(words) if w >> 26 == 0x25]:
            found.add(lo + i * 4 + sext(words[i] & 0x3FFFFFF, 26) * 4)
        found = {a for a in found if lo <= a < hi and not a & 3}
        order, tables = sorted(found), {}
        for a in [lo + i * 4 for i, w in enumerate(words) if w & 0xFFFFFC1F == 0xD61F0000]:
            k = bisect.bisect_right(order, a)
            where = (order[k - 1], order[k] if k < len(order) else hi) if k else None
            t = where and jump_tables.resolve(self.code, a, *where)
            if t:
                tables[a] = t, where
        # A table that leads out of its function and runs into the next table was given somebody else's bounds check.
        at = sorted({t.at for t, _w in tables.values() if t.targets})
        for a, (t, where) in tables.items():
            if t.targets and t.exact and not where[0] <= t.targets[0] <= t.targets[-1] < where[1]:
                k = bisect.bisect_right(at, t.at)
                if k < len(at) and at[k] < t.end:
                    tables[a] = jump_tables.resolve(self.code, a, *where, False), where
        bases = {t.base for t, _w in tables.values()}  # (also of a table that was not found: its br may go anywhere in the
        self.bases = bases
        self.tables = {a: t.targets for a, (t, _w) in tables.items() if t.targets}  # function, which must then stay whole)
        self.found_stats.update('tables_exact' if t.exact else 'tables_unbounded' for t, _w in tables.values() if t.targets)

        pages, formed = {}, set()
        for i in [i for i, w in enumerate(words) if w & 0x1F000000 == 0x10000000 or w & 0xFFC00000 == 0x91000000]:
            w, pc = words[i], lo + i * 4
            if w & 0x1F000000 == 0x10000000:
                imm = sext((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21)
                if w >> 31:
                    pages[w & 31] = (pc & ~0xFFF) + (imm << 12)
                else:
                    formed.add(pc + imm)
            else:
                # However far apart they are: compilers keep a page in a register over long stretches. The few that point into
                # the code are then checked: the register may have been given another value since.
                a = pages.get(w >> 5 & 31, 0) + (w >> 10 & 0xFFF)
                if lo <= a < hi and self.code.constant(w >> 5 & 31, pc, max(lo, pc - jump_tables.FAR * 4), 0) == a - (w >> 10 & 0xFFF):
                    formed.add(a)
        found |= {a for a in formed - bases if lo <= a < hi and not a & 3}

        src, dst = array.array('Q'), array.array('Q')
        for i in [i for i, w in enumerate(words) if w >> 26 == 5 or w & 0xFF000010 == 0x54000000 or w & 0x7C000000 == 0x34000000]:
            w = words[i]
            off = (sext(w & 0x3FFFFFF, 26) if w >> 26 == 5 else sext(w >> 5 & 0x3FFF, 14) if w & 0x7E000000 == 0x36000000
                   else sext(w >> 5 & 0x7FFFF, 19))
            if lo <= lo + (i + off) * 4 < hi:
                src.append(lo + i * 4)
                dst.append(lo + (i + off) * 4)
        for a, targets in self.tables.items():
            src.extend([a] * len(targets))
            dst.extend(targets)
        while True:
            order = sorted(found)
            new, keep_s, keep_d = set(), array.array('Q'), array.array('Q')
            for a, t in zip(src, dst):
                if t in found:
                    continue
                k = bisect.bisect_right(order, a)
                if not k:  # (before the first function: not translated)
                    continue
                if order[k - 1] <= t < (order[k] if k < len(order) else hi):
                    keep_s.append(a)
                    keep_d.append(t)
                else:
                    new.add(t)
            if not new:
                return order
            found |= new
            src, dst = keep_s, keep_d

    def jump_table(self, br_pc, entry, end):
        return self.tables.get(br_pc)

    def lift(self, a):
        if a in self.cache:
            return self.cache[a]
        n = self.stats['unsupported']
        ins = super().lift(a)
        if self.stats['unsupported'] > n:
            self.missing[a] = ins.code.partition('/* ')[2][:-3]
        return ins

    def reached(self, entry, end, tables):
        """Addresses that the function can get to from its start. A call counts as returning, so this is rather too many."""
        if 'all' in tables.values():
            return range(entry, end, 4)
        seen, todo = set(), [entry]
        while todo:
            a = todo.pop()
            while entry <= a < end and a not in seen:
                seen.add(a)
                ins = self.lift(a)
                if ins.kind in ('b', 'bcond'):
                    todo.append(ins.target)
                todo += tables.get(a, ())
                if ins.kind in ('b', 'br', 'ret', 'trap'):
                    break
                a += 4
        return seen

    def render(self, entry, end):
        first = (entry - self.lo) // 4
        for i, w in enumerate(self.words[first:(end - self.lo) // 4], first):
            if w & 0xFFFFFC1F == 0xD61F0000 and jump_tables.is_return(self.code, self.lo + i * 4, entry):
                self.words[i] = 0xD65F03C0
        labels, _ext, tables = self.scan(entry, end)
        if tables and 'all' not in tables.values():
            tables = Resolved(tables)
        labels = {x for x in labels if entry <= x < end}  # (a table's other targets are functions: the dispatcher finds them)
        tables.update({a: [x for x in t if entry <= x < end] for a, t in tables.items() if t != 'all'})
        lines = self.emit_function(entry, end, labels, tables, {})
        if 'all' in tables.values():
            # Every instruction is a label here, all reachable from one switch. Optimising that takes clang minutes and gigabytes.
            lines[0] = '__attribute__((optnone, noinline)) ' + lines[0]
            self.fallbacks.append(entry)
        here = [a for a in self.missing if entry <= a < end]
        if here:
            reached = self.reached(entry, end, tables)
            self.untranslated += [{'at': hex(a), 'function': hex(entry), 'why': self.missing[a], 'reachable': a in reached} for a in here]
        if isinstance(tables, Resolved):
            lines = [x.replace('goto L_dispatch;', '__attribute__((musttail)) return rt_dispatch(c);') for x in lines]
        if self.setjmp & {gen.fname(r) for r in self._refs}:
            # The second return, by longjmp, comes out of the host's _setjmp here, with the guest's registers already as they were.
            lines = [re.sub(r'(f_[0-9a-f]+)\(c\);', lambda m: f'if (!_setjmp(*(jmp_buf *)rt_setjmp(c))) {m.group()}' if m.group(1) in self.setjmp else m.group(), x)
                     if 'c->x[30] = ' in x else x for x in lines]
            # The host's frame must then live as long as the guest's. A tail call into the next piece of the guest's function would give
            # it up: longjmp would come back to whatever is there by then, and the host's registers would be lost.
            self.stats['setjmp_pieces'] += sum('musttail' in x for x in lines)
            lines = [x.replace('__attribute__((musttail)) return rt_dispatch(c);', '{ rt_dispatch(c); return; }') for x in lines]
            lines = [re.sub(r'__attribute__\(\(musttail\)\) return (f_[0-9a-f]+)\(c\);', r'{ \1(c); return; }', x) for x in lines]
            self.stats['setjmp'] += sum('_setjmp(' in x for x in lines)
        return lines, self._refs


def cut(order, hi):
    """Index ranges of the functions that go into each file; depends on nothing but their addresses."""
    out, first = [], 0
    for i, a in enumerate(order):
        end = order[i + 1] if i + 1 < len(order) else hi
        if i > first and (end - order[first] > FILE_TEXT or i - first >= FILE_FUNCTIONS):
            out.append((first, i))
            first = i
    if order:
        out.append((first, len(order)))
    return out


_job = None  # (module, function starts, output folder), in each process


def _start(name, path, base, order, tables, folder):
    global _job
    if _job is None or _job[0].name != name:
        _job = Module(name, path, base), order, folder
        _job[0].tables = tables


def _file(task):
    k, (first, last) = task
    m, order, folder = _job
    m.cache.clear()
    m.stats.clear()
    m.fallbacks.clear()
    m.missing.clear()
    m.untranslated.clear()
    body, refs = [], set()
    for i in range(first, last):
        lines, r = m.render(order[i], order[i + 1] if i + 1 < len(order) else m.hi)
        body += lines
        refs |= r
    head = ['#include "cpu.h"', '#include "simd.h"', '#include "cpu_extra.h"'] + [f'void {gen.fname(r)}(Cpu *c);' for r in sorted(refs)]
    if any('rt_setjmp(' in x for x in body):  # (only there: a line more in a header, and the whole game would be compiled again)
        head += ['#include <setjmp.h>', 'void *rt_setjmp(Cpu *c);']
    gen.write_if_changed(os.path.join(folder, f'{m.name}_{k:04d}.c'), '\n'.join(head + body) + '\n')
    m.stats.pop('br_dispatch', None), m.stats.pop('jumptables', None)
    return dict(m.stats), list(m.fallbacks), list(m.untranslated)


def table(m, order, folder):
    fns = '\n'.join(f'void {gen.fname(a)}(Cpu *c);' for a in order)
    gen.write_if_changed(os.path.join(folder, f'{m.name}_table.c'), f'#include "cpu.h"\n{fns}\n'
                         f'const uint64_t {m.name}_fn_addrs[] = {{\n' + ',\n'.join(hex(a) for a in order) + '};\n'
                         f'const GuestFn {m.name}_fn_ptrs[] = {{\n' + ',\n'.join(gen.fname(a) for a in order) + '};\n')


def generate(folder, modules, jobs, base=BASE, log=print):
    global _job
    os.makedirs(folder, exist_ok=True)
    made, out = set(), []
    for name, path in modules:
        t0 = time.time()
        m = Module(name, path, base)
        order = m.functions()
        tasks = list(enumerate(cut(order, m.hi)))
        stats, fallbacks, untranslated = Counter(m.found_stats), [], []
        _job = (m, order, folder)
        fork = sys.platform.startswith('linux')
        if jobs > 1 and len(tasks) > 1:
            with multiprocessing.get_context('fork' if fork else 'spawn').Pool(min(jobs, len(tasks)), _start,
                                                                              (name, path, base, order, m.tables, folder)) as pool:
                for s, f, u in pool.imap_unordered(_file, tasks, 4):
                    stats.update(s)
                    fallbacks += f
                    untranslated += u
        else:
            for t in tasks:
                s, f, u = _file(t)
                stats.update(s)
                fallbacks += f
                untranslated += u
        table(m, order, folder)
        made |= {f'{name}_{k:04d}.c' for k, _r in tasks} | {f'{name}_table.c'}
        size = m.nso.size + 0xFFF & ~0xFFF
        out.append({'name': name, 'build_id': m.nso.build_id, 'base': base, 'size': size, 'functions': len(order),
                    'files': len(tasks), 'stats': dict(stats), 'slow_functions': [hex(a) for a in sorted(fallbacks)],
                    'untranslated_reachable': sum(u['reachable'] for u in untranslated),
                    'untranslated': sorted(untranslated, key=lambda u: (not u['reachable'], u['at']))[:50]})
        log(f"{name}: at {base:#x}, {len(order)} functions, {len(tasks)} files, {dict(stats)}, {time.time() - t0:.0f} s")
        base = (base + size + 2 * ALIGN - 1) & ~(ALIGN - 1)  # (at least one unmapped page between modules)
        _job = None
    rows = ''.join(f'extern const uint64_t {m["name"]}_fn_addrs[];\nextern const GuestFn {m["name"]}_fn_ptrs[];\n' for m in out)
    rows += 'const RtModule rt_modules[] = {\n' + ''.join(
        f'    {{"{m["name"]}", "{m["build_id"]}", {m["base"]:#x}, {m["size"]:#x}, {m["functions"]}, {m["name"]}_fn_addrs, {m["name"]}_fn_ptrs}},\n'
        for m in out) + f'}};\nconst uint64_t rt_module_count = {len(out)};\n'
    gen.write_if_changed(os.path.join(folder, 'modules.c'), '#include "rt_modules.h"\n' + rows)
    with open(os.path.join(folder, 'modules.json'), 'w') as f:
        json.dump(out, f, indent=1)
    with open(os.path.join(folder, 'generator.txt'), 'w') as f:
        f.write(VERSION)
    for fn in os.listdir(folder):  # an earlier run's extra files
        if re.fullmatch(r'\w+_(\d{4}|table)\.c', fn) and fn not in made:
            os.remove(os.path.join(folder, fn))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder')
    ap.add_argument('modules', nargs='+', metavar='name=file')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 1)
    ap.add_argument('--base', type=lambda s: int(s, 0), default=BASE)
    a = ap.parse_args()
    modules = [m.partition('=')[::2] for m in a.modules]
    for name, path in modules:
        if not re.fullmatch(r'[a-z][a-z0-9_]*', name) or not os.path.isfile(path):
            sys.exit(f'{name}={path}: want a lower-case name and an existing file')
    if len({n for n, _p in modules}) != len(modules):
        sys.exit('two modules have the same name')
    generate(a.folder, modules, a.jobs, a.base, lambda s: print(s, file=sys.stderr, flush=True))


if __name__ == '__main__':
    main()
