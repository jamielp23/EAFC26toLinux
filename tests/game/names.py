"""Says what the functions are about in which the program spent its last seconds, from the `[busy]` lines that the runtime writes: the
short texts that such a function uses, as far as they look like names or messages. At most PER_FUNCTION for each and MOST in all."""
import os
import re
import sys

PER_FUNCTION, MOST, LONGEST = 4, 400, 80
BUSY = re.compile(r'\[busy\] thread (\d+): (\d+) (\w+)\+0x([0-9a-f]+)')
SET = re.compile(r'c->x\[(\d+)\] = \(uint64_t\)\((0x[0-9a-f]+)ull\);')
ADD = re.compile(r'c->x\[(\d+)\] = \(uint64_t\)\(c->x\[(\d+)\] \+ (0x[0-9a-f]+)ull\);')
CLEARED = re.compile(r'c->x\[(\d+)\]\s*=(?!=)')


def addresses(lines):
    """The constant addresses that a translated function computes, in order."""
    known, out = {}, []
    for line in lines:
        if m := SET.search(line):
            known[m.group(1)] = int(m.group(2), 16)
            out.append(known[m.group(1)])
        elif (m := ADD.search(line)) and m.group(2) in known:
            known[m.group(1)] = known[m.group(2)] + int(m.group(3), 16)
            out.append(known[m.group(1)])
        else:
            for r in CLEARED.findall(line):
                known.pop(r, None)
    return list(dict.fromkeys(out))


def text_at(image, at):
    end = image.find(b'\0', at, at + 400)
    if at < 0 or end - at < 4 or (at and 32 <= image[at - 1] < 127):  # (the middle of another text is not one)
        return None
    s = image[at:end]
    return s[:LONGEST].decode() if all(32 <= c < 127 for c in s) and re.search(rb'[A-Za-z]{3}', s) else None


def busy(log, folder, modules):
    """modules: {name: (base, image)}. Only functions of modules without names of their own."""
    wanted = {}
    for line in log:
        if (m := BUSY.match(line)) and m.group(3) in modules and '(' not in line:
            wanted.setdefault(modules[m.group(3)][0] + int(m.group(4), 16), (m.group(3), []))[1].append(m.group(1))
    marks = {f'void f_{a:x}(Cpu *c) {{': a for a in wanted}
    found = {}
    for file in sorted(os.listdir(folder)):
        if not re.fullmatch(r'\w+_\d+\.c', file):
            continue
        with open(os.path.join(folder, file)) as f:
            body = None
            for line in f:
                if line.startswith('void f_'):
                    body = found.setdefault(marks[line.rstrip()], []) if line.rstrip() in marks else None
                elif body is not None:
                    body.append(line)
    out = []
    for a, (name, threads) in wanted.items():
        base, image = modules[name]
        texts = [t for t in (text_at(image, x - base) for x in addresses(found.get(a, []))) if t][:PER_FUNCTION]
        if texts:
            out.append(f'[names] {name}+{a - base:#x}, thread {",".join(dict.fromkeys(threads))}: ' + ' | '.join(texts))
    return out[:MOST]


def images(folder, paths):
    import json

    from nso_image import NroImage, NsoImage
    with open(os.path.join(folder, 'modules.json')) as f:
        about = json.load(f)
    out = {}
    for m, path in zip(about, paths):
        with open(path, 'rb') as f:
            nro = f.read(0x14)[0x10:] == b'NRO0'
        out[m['name']] = m['base'], bytes((NroImage if nro else NsoImage).load(path).image)
    return out


if __name__ == '__main__':  # report, folder with the C files, modules
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'tools', 'analysis'))
    with open(sys.argv[1], errors='replace') as f:
        print('\n'.join(busy(f.read().splitlines(), sys.argv[2], images(sys.argv[2], sys.argv[3:]))))
