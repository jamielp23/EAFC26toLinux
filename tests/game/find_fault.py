"""Says which operation of the game or of the runtime crashed, from the `place` lines that the runtime writes.

The runtime has debugging information, the game's code has none. So the one C file with the function that crashed is compiled again
with line numbers, which leaves the machine code as it was (that is checked). The result names the operation at which the program crashed
and where the address it used came from: at most STEPS short lines, not the function.
"""
import os
import re
import subprocess
import sys
import tempfile

import machine_code
import run_game

STEPS = 8
# Functions whose crash no line explained. Their files are compiled without the optimiser for the next start (start_game.py): each operation
# then has its own machine code, and the report can name it. If the crash is gone with that, it came from the optimised code and is NOT solved.
# With each, the machine instructions at which the optimised version crashed, to look at them again.
# (Not for functions big enough for the fault that run_game.HUGE avoids: they are compiled anew already.)
SUSPECTS = {'f_7004f18520': ([], '')}
SET = r'c->x\[(\d+)\]\s*=(?!=)'


def output(*cmd):
    return subprocess.run(cmd, capture_output=True, text=True, errors='replace', check=True).stdout


def symbols(path):
    """[(name, address, size)]: static functions of several files can share a name."""
    found = []
    for line in output('nm', '-S', '--defined-only', path).splitlines():
        p = line.split()
        if len(p) == 4 and p[2] in 'tTwW':
            found.append((p[3], int(p[0], 16), int(p[1], 16)))
    return found


def short(line):
    line = re.sub(r'\((?:uint|int)\d+_t\)', '', line.replace('c->', ''))
    line = re.sub(r'\buint\d+_t ', '', line)
    return re.sub(r'(0x[0-9a-f]+|\b\d+)ull\b', r'\1', line).strip()[:160]


def back(lines, at, wanted, steps):
    """Goes back through the text from line `at` to the operations that made the wanted registers. Returns them and what is still wanted
    where the function begins: its own arguments."""
    out, jumps, slots = [], False, set()
    for i in range(at, -1, -1):
        line = lines[i]
        if line.startswith('void f_'):
            return out, {r for r in wanted if r < 8}
        if not wanted and not slots or len(out) >= steps:
            break
        jumps |= line.startswith('L_')
        perhaps = '(perhaps, there are jumps in between) ' if jumps else ''
        call = re.search(r'\b(f_[0-9a-f]+|rt_dispatch)\(c\);', line)
        if call:
            if gone := sorted(r for r in wanted if r < 19):
                out.append(f'{", ".join(f"x{r}" for r in gone)}: left by the call of {call.group(1)}')
                wanted = wanted - set(gone)
            continue
        ea = re.search(r'\bea = ([^;]*);', line)
        kept = re.search(r'ST64\(ea, c->x\[(\d+)\]\)', line)
        if ea and kept and ea.group(1) in slots:  # (put aside on the stack)
            slots = slots - {ea.group(1)}
            wanted = wanted | {int(kept.group(1))}
            out.append(perhaps + 'before: ' + short(line))
            continue
        made = {int(r) for r in re.findall(SET, line)}
        if made & wanted:
            out.append(perhaps + 'before: ' + short(line))
            if ea and ea.group(1).startswith('c->sp '):
                slots = slots | {ea.group(1)}
            wanted = wanted - made | {int(r) for r in re.findall(r'c->x\[(\d+)\]', re.sub(SET, '', line))}
    return out, set()


def origin(lines, at):
    """The operation in line `at` and those that made the address it used."""
    line = lines[at]
    m = re.search(r'\bea = ([^;]*);', line)
    wanted = {int(r) for r in re.findall(r'c->x\[(\d+)\]', m.group(1) if m else line)}
    if not m:
        wanted -= {int(r) for r in re.findall(SET, line)}
    return ['crashed: ' + short(line)] + back(lines, at - 1, wanted, STEPS - 1)[0]


def machine(program, start, place):
    """The machine instruction at `place` and the few before it, for what no line explains."""
    text = output('objdump', '-d', '--no-show-raw-insn', f'--start-address={start:#x}', f'--stop-address={place + 16:#x}', program)
    lines = [x for x in text.splitlines() if re.match(r'\s*[0-9a-f]+:\t', x)]
    at = next((i for i, x in enumerate(lines) if int(x.split(':')[0], 16) == place), None)
    if at is None:
        return ['machine: no instruction begins there']
    return [('crashed, machine: ' if i == at else 'machine: ') + ' '.join(lines[i].split()) for i in range(max(0, at - 6), at + 1)]


def pointers(log, table, place):
    """The host's registers that point into the program itself, by name."""
    text = '\n'.join(x for x in log if x.startswith('[fatal]   host '))
    code = next((int(m[1], 16) for x in log if (m := re.search(r', host code ([0-9a-f]+)$', x))), 0)
    out = []
    for name, value in re.findall(r'\b(ax|bx|cx|dx|si|di|bp|sp|8|9|1[0-5]) ([0-9a-f]+)', text):
        at = int(value, 16) - (code - place)
        found = next((x for x in table if x[1] <= at < x[1] + x[2]), None)
        if found:
            title = output('c++filt', found[0]).strip()[:120]
            out.append(f'register {name} holds a place in the program: {title}+{at - found[1]:#x} (of {found[2]:#x})')
    return out


def suspects(folder, say=print):
    """Compiles the files of SUSPECTS without the optimiser. Returns ({object: object to link instead of it}, lines for the report)."""
    instead, out = {}, []
    inc = [x for d in run_game.INCLUDE for x in ('-I', d)]
    for name, (pattern, register) in SUSPECTS.items():
        file = file_of(name, folder)
        if not file:
            continue
        c = os.path.join(folder, file)
        o, plain = c + '.o', c + '.plain.o'
        try:
            insns = machine_code.disassemble(o, name)
            jumps = sum(x.op.startswith('j') for x in insns)
            if jumps >= run_game.HUGE_JUMPS:
                out.append(f'{name}: {len(insns)} machine instructions with {jumps} jumps, so big that only its new compilation is tried')
                continue
            places = machine_code.like(insns, pattern) if pattern else []
            out.append(f'{name}: {len(insns)} machine instructions with {jumps} jumps, {len(places)} places like the one of the crash')
            for p in places[:3]:
                out += machine_code.origin(insns, p, register)
            if not os.path.exists(plain) or os.path.getmtime(plain) <= max(os.path.getmtime(c), os.path.getmtime(o)):
                say(f'  Compiling {file} without the optimiser, to find the place of a crash')
                subprocess.run(['clang', *run_game.CFLAGS, '-O0', *inc, '-c', c, '-o', plain + '.part'], check=True, capture_output=True)
                os.replace(plain + '.part', plain)
            instead[o] = plain
            out.append(f'{name}: this start has its file without the optimiser')
        except (OSError, subprocess.CalledProcessError) as e:
            out.append(f'{name}: not looked at: {type(e).__name__}')
        with open(c) as f:
            text = f.read()
        body = text[text.index(f'\nvoid {name}(Cpu *c) {{'):]
        body = body[:body.find('\n}\n')]
        out.append(f'{name}: {body.count(chr(10))} lines, {body.count("_setjmp(")} calls of setjmp, {body.count("musttail")} jumps out')
    return instead, ['[suspect] ' + x for x in out]


def file_of(name, folder):
    """The C file with this function."""
    for file in sorted(os.listdir(folder)):
        if re.fullmatch(r'\w+_\d+\.c', file):
            with open(os.path.join(folder, file)) as f:
                if f'\nvoid {name}(Cpu *c) {{' in f.read():
                    return file
    return None


def in_game(name, offset, size, folder):
    """The lines of the C file with this function and the index of the one at `offset`; or a text that says why not."""
    file = file_of(name, folder)
    if not file:
        return 'its C file was not found'
    with open(os.path.join(folder, file)) as f:
        text = f.read()
    inc = [x for d in run_game.INCLUDE for x in ('-I', d)]
    with tempfile.TemporaryDirectory(dir=folder) as t:
        o = os.path.join(t, 'lines.o')
        for flags in ([], ['-O0']):
            subprocess.run(['clang', *run_game.CFLAGS, *flags, *inc, '-gline-tables-only', '-c', os.path.join(folder, file), '-o', o], check=True, capture_output=True)
            start, now = next(((a, s) for n, a, s in symbols(o) if n == name), (0, 0))
            if now == size:
                break
        else:
            return 'the function came out different with line numbers, so the place is not known'
        where = output('addr2line', '-i', '-e', o, hex(start + offset)).split()
    lines = text.split('\n')
    for w in where:  # (from the innermost inlined function outwards)
        path, _, number = w.partition(':')
        if os.path.basename(path) == file and number.isdigit() and int(number):
            return lines, int(number) - 1
    return 'no line belongs to this place'


def looked(log, folder):
    """Who passed the argument that a `[look]` note of the runtime is about: from the call back through the callers, while it is their own
    argument. The places are the guest's return addresses, which stand in the C files at each call."""
    notes = [x for x in log if x.startswith('[look] ')]
    if not notes or not (m := re.match(r'\[look\] x(\d+) ', notes[0])):
        return []
    files = []
    for file in sorted(os.listdir(folder)):
        if re.fullmatch(r'\w+_\d+\.c', file):
            files.append(os.path.join(folder, file))
    marks = {int(x.split()[2], 16): f'c->x[30] = {x.split()[2]}ull;' for x in notes[1:] if x.startswith('[look] place ')}
    found = {}
    for file in files:
        with open(file) as f:
            text = f.read()
        for a, mark in marks.items():
            if a not in found and mark in text:
                lines = text.split('\n')
                found[a] = lines, next(i for i, x in enumerate(lines) if mark in x)
    out, wanted, used = [notes[0][7:]], {int(m.group(1))}, 0
    for a in marks:
        if a not in found:
            out.append(f'the call before {a:#x} was not found')
            break
        lines, at = found[a]
        steps, wanted = back(lines, at - 1, wanted, STEPS - used)
        out += [f'passed on by the call before {a:#x}', *steps]
        used += len(steps)
        if not wanted:
            break
        out.append(', '.join(f'x{r}' for r in sorted(wanted)) + ': its own argument')
    return ['[look] ' + x for x in out]


def summary(log, program, folder):
    places = [int(x.split()[2], 16) for x in log if re.fullmatch(r'\[fatal\]   place 0x[0-9a-f]+', x)]
    if not places:
        return []
    out = []
    try:
        table = symbols(program)
        for i, p in enumerate(places):
            name, start, size = next((x for x in table if x[1] <= p < x[1] + x[2]), ('', 0, 0))
            if re.fullmatch(r'f_[0-9a-f]+', name) and i:
                out.append(f'called from the game, {name}')
            elif re.fullmatch(r'f_[0-9a-f]+', name):
                out.append(f'in the game, {name}')
                found = in_game(name, p - start, size, folder)
                clear = not isinstance(found, str) and 'ea' in found[0][found[1]]
                out += [found] if isinstance(found, str) else origin(*found)
                if not clear:  # (a line that touches no memory does not explain it either)
                    out += machine(program, start, p)
                out += pointers(log, table, p)
                if not clear and (m := re.search(r'\(%r(1[0-5]|[89]|[a-ds][ipx])\)(?:,%\w+)*$', machine(program, start, p)[-1])):
                    out += machine_code.origin(machine_code.disassemble(program, name), p, m[1])
            elif name:
                line = output('addr2line', '-e', program, hex(p)).split()[0]
                called = output('c++filt', name).strip()
                out.append(f'in the runtime, {called[:120]} at {os.path.basename(line)}')
            else:
                out.append('in a library of the system')
    except (OSError, subprocess.CalledProcessError) as e:
        out.append(f'not found: {type(e).__name__}')
    return ['[place] ' + x for x in out]


if __name__ == '__main__':
    with open(sys.argv[1], errors='replace') as f:
        text = f.read().splitlines()
    print('\n'.join(looked(text, sys.argv[3]) + summary(text, *sys.argv[2:4])))
