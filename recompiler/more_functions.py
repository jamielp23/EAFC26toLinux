"""Functions that the translation did not find, translated afterwards into files of their own (more_0000.c ..., more_table.c), so that the rest of
the game need not be compiled again. The runtime looks there when its main tables do not have an address.

generate.py knows a function by a call, a symbol or a pointer in the data, or by its address formed in the code, if a simple search back from there finds
the page. What only a longer search finds is taken here with less certainty, because one too many costs a little space and one too few stops the game:
  - an address formed from a page that any instruction of the same function puts into that register, also by way of other registers or the stack;
  - the addresses at which an earlier start stopped ("no function at main+0x...").
"""
import bisect
import json
import os
import re
import time
from collections import Counter

import generate
import jump_tables
from generate import gen
from lifter import sext

VERSION = '1'
KNOWN = {'c4d335206d970e73': [0x5A5AB00]}  # by the start of the module's build id: where a start has stopped, from its beginning
MISSED = re.compile(r'\[(?:end|fatal)\] no function at (\w+)\+0x([0-9a-f]+)')
MOST_PAIRS = 200000  # (of pages and offsets in one function: beyond, only the plain search)


def ends(w):
    """Whether the code before an address does not run on into it: b, br, ret, brk, udf, or a filler."""
    return w >> 26 == 5 or w & 0xFF9FFC1F == 0xD61F0000 or w & 0xFFE0001F == 0xD4200000 or w < 0x10000 or w == 0xD503201F


def begins(w):
    """Whether it looks like a function's first instruction: it makes room on the stack or saves registers there, or is a landing place."""
    return (w & 0xFF8003FF == 0xD10003FF or w & 0x7FC003E0 == 0x298003E0 or w & 0x7FC003E0 == 0x2D8003E0 or w & 0xFFC003E0 == 0x6D8003E0 or w & 0xFFE00FE0 == 0xF8000FE0
            or w & 0xFFE00FE0 == 0xFC000FE0 or w in (0xD503245F, 0xD50324DF, 0xD503233F))


def formed(m, order):
    """(sure, likely): addresses in the code that some function may form, without those already known."""
    lo, hi, words, known = m.lo, m.hi, m.words, set(order)
    of_interest = [i for i, w in enumerate(words) if w & 0x9F000000 == 0x90000000 or w & 0xFF800000 == 0x91000000 or w & 0xFFE0FFE0 == 0xAA0003E0
                   or w & 0xFFC003E0 in (0xF90003E0, 0xF94003E0)]
    sure, likely = set(), set()
    pages, offsets, kept, last, k, start, end = {}, [], {}, {}, 0, lo, lo

    def finish():
        if sum(len(pages.get(r, ())) for r, _a in offsets) > MOST_PAIRS:
            return
        for r, add in offsets:
            for p in pages.get(r, ()):
                a = p + add
                if lo <= a < hi and not a & 3 and a not in known:
                    before, first = words[(a - lo) // 4 - 1] if a > lo else 0, words[(a - lo) // 4]
                    if ends(before) and begins(first):
                        likely.add(a)
    for i in of_interest:
        pc, w = lo + i * 4, words[i]
        if pc >= end:
            finish()
            pages, offsets, kept, last = {}, [], {}, {}
            while k < len(order) and order[k] <= pc:
                k += 1
            start, end = order[k - 1] if k else lo, order[k] if k < len(order) else hi
        d, n = w & 31, w >> 5 & 31
        if w & 0x9F000000 == 0x90000000:  # adrp
            v = (pc & ~0xFFF) + (sext((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21) << 12)
            last[d] = v
            pages.setdefault(d, set()).add(v)
        elif w & 0xFF800000 == 0x91000000:  # add
            v = (w >> 10 & 0xFFF) << (12 if w >> 22 & 1 else 0)
            if n != 31:
                offsets.append((n, v))
            now = last.get(n)
            last[d] = now + v if now is not None else None
            a = last[d]
            if a is not None and lo <= a < hi and not a & 3 and a not in known and (begins(words[(a - lo) // 4]) or a not in m.bases and ends(words[(a - lo) // 4 - 1] if a > lo else 0)):
                if m.code.constant(n, pc, start, end) == a - v:  # (nothing else is put into the register in between)
                    sure.add(a)
        elif w & 0xFFE0FFE0 == 0xAA0003E0:  # mov
            s = w >> 16 & 31
            last[d] = last.get(s)
            if s in pages:
                pages.setdefault(d, set()).update(pages[s])
        elif w & 0xFFC003E0 == 0xF90003E0:  # str to the stack
            kept.setdefault(w >> 10 & 0xFFF, set()).update(pages.get(d, ()))
        elif w & 0xFFC003E0 == 0xF94003E0:  # ldr from there
            last[d] = None
            if kept.get(w >> 10 & 0xFFF):
                pages.setdefault(d, set()).update(kept[w >> 10 & 0xFFF])
    finish()
    return sure, likely - sure


def why(m, order, a):
    """For the report: what in the code leads to an address that was not found, without the code itself."""
    if not m.lo <= a < m.hi or a & 3:
        return 'not a place in the code'
    k = bisect.bisect_right(order, a) - 1
    at = (a - m.lo) // 4
    out = [f'{a - order[k]:#x} after the start of {order[k] - m.base:#x}' if k >= 0 else 'before the first function',
           f'the code before it {"ends" if at and ends(m.words[at - 1]) else "runs on"}', f'it {"begins" if begins(m.words[at]) else "does not begin"} like a function']
    page, low = a & ~0xFFF, a & 0xFFF
    places = [i for i, w in enumerate(m.words) if w & 0x9F000000 == 0x90000000 and (m.lo + i * 4 & ~0xFFF) + (sext((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21) << 12) == page]
    out.append(f'{len(places)} instructions form its page' + ('; taken for the base of a jump table' if a in m.bases else ''))
    for i in places[:200]:
        pc = m.lo + i * 4
        k = bisect.bisect_right(order, pc)
        end = order[k] if k < len(order) else m.hi
        adds = [j for j in range(i + 1, (end - m.lo) // 4) if m.words[j] & 0xFFC00000 == 0x91000000 and m.words[j] >> 10 & 0xFFF == low]
        if adds:
            same = m.words[adds[0]] >> 5 & 31 == m.words[i] & 31
            out.append(f'at {pc - m.base:#x}, and {adds[0] - i} instructions later its rest is added, {"in the same register" if same else "in another register"}')
    return '; '.join(out[:12])


def translate(m, order, wanted):
    """C for the functions at `wanted` and whatever they reach that is no function yet. Returns {address: lines} and what they call."""
    known, extra = set(order), {a for a in wanted if m.lo <= a < m.hi and not a & 3} - set(order)
    done = {}
    while True:
        every = sorted(known | extra)
        out, refs, new = {}, set(), set()
        for a in sorted(extra):
            k = bisect.bisect_right(every, a)
            end = every[k] if k < len(every) else m.hi
            if (a, end) not in done:
                lines, r = m.render(a, end)
                done[a, end] = lines, set(r) | {t for at in range(a, end, 4) for t in m.tables.get(at, ()) if not a <= t < end}
            out[a] = done[a, end][0]
            refs |= done[a, end][1]
        new = (new | {r for r in refs if m.lo <= r < m.hi}) - known - extra
        if not new:
            return out, refs
        extra |= new


def bring_up_to_date(folder, paths, log_lines=(), say=print):
    """Writes the files, if there is anything new. Returns (whether they changed, lines for the report). `paths`: the modules' files in order."""
    state = os.path.join(folder, 'more.json')
    with open(os.path.join(folder, 'modules.json')) as f:
        about = json.load(f)
    try:
        with open(state) as f:
            old = json.load(f)
    except (OSError, ValueError):
        old = {}
    builds = [m['build_id'] for m in about]
    missed = {(n, a) for n, a in old.get('missed', [])} if old.get('builds') == builds else set()
    before = set(missed)
    missed |= {(x.group(1), int(x.group(2), 16)) for x in map(MISSED.match, log_lines) if x}
    now = {'version': VERSION + generate.VERSION, 'builds': builds, 'missed': sorted(missed)}
    if {k: old.get(k) for k in now} == json.loads(json.dumps(now)) and os.path.isfile(os.path.join(folder, 'more_table.c')):
        return False, old.get('report', [])
    say('  Looking for functions that the translation missed (a minute or two)')
    t0, report, bodies, externs = time.time(), [], {}, set()
    for row, path in zip(about, paths):
        m = generate.Module(row['name'], path, row['base'])
        order = m.functions()
        ours = {a for n, a in missed if n == row['name']} | set(KNOWN.get(row['build_id'][:16], []))
        for a in sorted(ours):
            report.append(f'[more] {row["name"]}+{a:#x}{" (new)" if (row["name"], a) not in before else ""}: {why(m, order, m.base + a)}')
        sure, likely = formed(m, order)
        out, refs = translate(m, order, sure | likely | {m.base + a for a in ours})
        bodies.update(out)
        externs |= refs
        found = Counter('sure' if a in sure else 'likely' if a in likely else 'missed' if a - m.base in ours else 'reached from those' for a in out)
        report.append(f'[more] {row["name"]}: {len(out)} functions besides the {len(order)} known ones: ' + (', '.join(f'{n} {k}' for k, n in sorted(found.items())) or 'none'))
        caught = [a for a in ours if m.base + a in sure | likely]
        if ours:
            report.append(f'[more] of the {len(ours)} at which a start stopped, the longer search finds {len(caught)} by itself')
    for f in os.listdir(folder):
        if re.fullmatch(r'more_(\d{4}|table)\.c', f):
            os.remove(os.path.join(folder, f))
    head = ['#include "cpu.h"', '#include "simd.h"', '#include "cpu_extra.h"', '#include <setjmp.h>', 'void *rt_setjmp(Cpu *c);']
    name = gen.fname
    todo, files = sorted(bodies), 0
    while todo:
        part, size = [], 0
        while todo and (not part or size + len(bodies[todo[0]]) < 12000):
            size += len(bodies[todo[0]])
            part.append(todo.pop(0))
        text = [x for a in part for x in bodies[a]]
        used = sorted(set(re.findall(r'\bf_[0-9a-f]+\b', '\n'.join(text))))
        with open(os.path.join(folder, f'more_{files:04d}.c'), 'w') as f:
            f.write('\n'.join(head + [f'void {u}(Cpu *c);' for u in used] + text) + '\n')
        files += 1
    order = sorted(bodies)
    with open(os.path.join(folder, 'more_table.c'), 'w') as f:
        f.write('#include "cpu.h"\n' + ''.join(f'void {name(a)}(Cpu *c);\n' for a in order) + f'const uint64_t rt_more_count = {len(order)};\n'
                'const uint64_t rt_more_addrs[] = {\n' + ',\n'.join([hex(a) for a in order] + ['0']) + '};\n'
                'const GuestFn rt_more_ptrs[] = {\n' + ',\n'.join([name(a) for a in order] + ['0']) + '};\n')
    report.append(f'[more] {len(order)} functions in {files} files, {time.time() - t0:.0f} s')
    with open(state, 'w') as f:
        json.dump({**now, 'report': report}, f)
    return True, report
