"""Where a register of a compiled function got its value: for a crash that no line of the C file explains.

Reads the function's machine code from a program or an object file, follows all ways back from one instruction, through a value that was put
aside on the stack too, and names each instruction that can have set the register. A way on which nothing set it is named as well: then the
machine code itself is at fault, not what it was given. The result is a few single instructions, not the function.
"""
import re
import subprocess
from collections import namedtuple

Insn = namedtuple('Insn', 'at op args')
FAMILY = {n: [f'r{n}', f'e{n}', n] for n in ('ax', 'bx', 'cx', 'dx', 'si', 'di', 'bp', 'sp')} | {str(n): [f'r{n}', f'r{n}d', f'r{n}w', f'r{n}b'] for n in range(8, 16)}
NO_RESULT = re.compile(r'cmp|test|push|j|call|ret|ud2|nop|bt[lqw]?$|v?u?comis|vptest|prefetch|set.*fence')
STACK = re.compile(r'(-?(?:0x)?[0-9a-f]*)\(%rsp\)$')


def disassemble(path, name):
    """The function's instructions, in order."""
    text = subprocess.run(['objdump', '-d', '--no-show-raw-insn', f'--disassemble={name}', path], capture_output=True, text=True, check=True).stdout
    out = []
    for line in text.splitlines():
        if m := re.match(r'\s*([0-9a-f]+):\t(\S+)\s*([^#]*)', line):
            out.append(Insn(int(m[1], 16), m[2], m[3].strip()))
    return out


def operands(args):
    return re.split(r',\s*(?![^()]*\))', args) if args else []


def ways(insns):
    """For each instruction, the ones that can come right before it. A place that only a table of jumps can lead to follows every such jump."""
    index, before = {x.at: i for i, x in enumerate(insns)}, [[] for _ in insns]
    tables = [i for i, x in enumerate(insns) if x.op.startswith('jmp') and x.args.startswith('*')]
    for i, x in enumerate(insns):
        if x.op.startswith('j') and (m := re.match(r'([0-9a-f]+)\b', x.args)) and int(m[1], 16) in index:
            before[index[int(m[1], 16)]].append(i)
        if i + 1 < len(insns) and not x.op.startswith(('jmp', 'ret', 'ud2')):
            before[i + 1].append(i)
    for i in range(1, len(insns)):
        if not before[i] and insns[i].op[:3] not in ('nop', 'cs', 'dat', 'xch', 'int'):
            before[i] = list(tables)
    return before


def sets(x, register, slot):
    """Whether the instruction writes the register, or the place on the stack."""
    if x.op.startswith('pop'):
        return slot is None and x.args[1:] in FAMILY[register]
    if NO_RESULT.match(x.op) and not x.op.startswith('set'):
        return False
    ops = operands(x.args)
    if not ops:
        return False
    if slot is not None:
        m = STACK.match(ops[-1])
        return bool(m) and int(m[1] or '0', 16) == slot
    names = ['%' + r for r in FAMILY[register]]
    return ops[-1] in names or x.op.startswith('xchg') and ops[0] in names


def back(insns, before, start, register, slot=None):
    """(instructions that can have set it, whether some way comes from the function's beginning without one, how many instructions that way has)"""
    seen, now, found, bare, steps = {start}, [start], set(), None, 0
    while now:
        after = []
        for i in now:
            if i == 0:
                bare = steps if bare is None else bare
            for p in before[i]:
                if p in seen:
                    continue
                seen.add(p)
                if sets(insns[p], register, slot):
                    found.add(p)
                else:
                    after.append(p)
        now, steps = after, steps + 1
    return sorted(found), bare


def shown(x):
    return f'{x.at:x}: {x.op} {x.args}'.strip()


def origin(insns, place, register, most=10):
    """Lines that say how the register can have got its value before the instruction at `place`."""
    index = next((i for i, x in enumerate(insns) if x.at == place), None)
    if index is None:
        return ['no instruction begins there']
    before, out = ways(insns), []
    came = [p for p in before[index] if p != index - 1]
    first = index
    while not came and before[first] and first > 0:  # (the beginning of the straight piece with it)
        first -= 1
        came = [p for p in before[first] if p != first - 1]
    out.append(f'{shown(insns[first])}: jumps from {len(came)} places lead there' + ''.join(f'; {shown(insns[p])}' for p in came[:4]))
    found, bare = back(insns, before, index, register)
    what = f'%{FAMILY[register][0]}'
    out.append(f'{what} can have been set by {len(found)} instructions' + (f', or by none at all, on a way of {bare} instructions from the beginning' if bare is not None else ''))
    slots = []
    for p in found[:most]:
        out.append('  ' + shown(insns[p]))
        ops = operands(insns[p].args)
        if insns[p].op.startswith('mov') and len(ops) == 2 and (m := STACK.match(ops[0])):
            slots.append((p, int(m[1] or '0', 16)))
    for s in dict.fromkeys(s for _p, s in slots):
        found, bare = set(), None
        for p in (p for p, t in slots if t == s):
            f, b = back(insns, before, p, register, s)
            found |= set(f)
            bare = b if bare is None else bare
        out.append(f'{s:#x}(%rsp) can have been set by {len(found)} instructions' + (f', or by none at all, on a way of {bare} instructions from the beginning' if bare is not None else ''))
        out += ['  ' + shown(insns[p]) for p in sorted(found)[:most]]
    return out


def like(insns, pattern):
    """The addresses of the last instructions of all places where these stand one after another."""
    text = [f'{x.op} {x.args}' for x in insns]
    return [insns[i + len(pattern) - 1].at for i in range(len(insns)) if text[i:i + len(pattern)] == pattern]
