"""Finds out why the graphics driver takes long for some of the game's fragment shaders. start_game.py runs this by itself.

Each one named in a line "... s for building pipelines: ..." of a start is compiled again on its own, without the driver's
cache, as it is and with one thing changed at a time. The lines hold times, counts and places in the driver, no shader code. A shader is
measured once: what came out is kept in slow-shaders.json beside the report.
"""
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

sys.dont_write_bytecode = True
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# Those of the twenty-ninth start, 17 to 19 seconds each (hashes, no shader code)
SEEN = ['2f75d0f4b567782c.frag', '55c6ace86b10bdc7.frag', 'b8f314dc92d0566b.frag', 'ba6ea9e8f1adeba8.frag']
SLOW, MOST, LIMIT = 3, 4, 50  # seconds that count as slow; shaders at a time; seconds for one measurement


def small_array(text):
    return re.sub(r'(lmem\[\(\(la >> 2\) \+ \d+u\) & )127u|(lmem\[\(la >> 2\) & )127u', r'\g<1>\g<2>63u', re.sub(r'uint lmem\[128\]', 'uint lmem[64]', text)).replace('li_ < 128;', 'li_ < 64;')


CHANGES = {  # how it is called in the report: (what changes in the shader's text, options, environment)
    'as it is': (None, [], {}),
    'with a local array of 64 words': (small_array, [], {}),
    'memory by address without a search': (lambda t: re.sub(r'uint64_t x_at\(uint64_t a, uint n\) \{.*?\n\}\n', 'uint64_t x_at(uint64_t a, uint n) { return a + uint64_t(yn.x); }\n', t, flags=re.S), [], {}),
    'textures the same for all pixels': (lambda t: t.replace('nonuniformEXT(', '('), [], {}),
    'driver told not to optimise': (None, ['--plain'], {}),
    'compiler without its optimiser': (None, [], {'ACO_DEBUG': 'noopt'}),
    'compiler without its scheduler': (None, [], {'ACO_DEBUG': 'nosched'}),
}


def counts(text):
    main = text[text.index('void main'):]
    n = lambda p: len(re.findall(p, main))  # noqa: E731
    array = re.search(r'uint lmem\[(\d+)\]', main)
    return (f'{main.count(chr(10))} lines, {n(r"  uint r[0-9]+ = 0u;")} registers, {n(r"if [(]")} conditions, {n(r"} while [(]")} loops, {n(r"switch [(]pc[)]")} switches, '
            f'{n(r"texture[A-Za-z]*[(]|texelFetch[A-Za-z]*[(]")} texture reads, {n(r"x_at[(]")} reads by address, ' + (f'{n("lmem.[(]")} uses of an array of {array.group(1)} words' if array else 'no array'))


def slow_ones(lines):
    found = {}
    for x in lines:
        m = re.search(r'\[vulkan\] ([\d.]+) s for building pipelines: \w+\.vert (\w+\.frag)$', x)
        if m and float(m.group(1)) >= SLOW:
            found[m.group(2)] = max(found.get(m.group(2), 0), float(m.group(1)))
    return sorted(found, key=found.get, reverse=True)


def measure(program, folder, name, change):
    edit, options, environment = CHANGES[change]
    with open(os.path.join(folder, 'shaders', name)) as f:
        text = f.read()
    new = edit(text) if edit else text
    if edit and new == text:
        return None  # (it has nothing of the kind)
    path = os.path.join(folder, 'slow', f'{name[:-5]}-{list(CHANGES).index(change)}.frag')
    with open(path, 'w') as f:
        f.write(new)
    r = subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.3', path, '-o', path + '.spv'], capture_output=True, text=True)
    if r.returncode:
        return 'not valid GLSL', []
    try:
        r = subprocess.run([program, *options, path + '.spv'], capture_output=True, text=True, timeout=LIMIT, env=dict(os.environ, MESA_SHADER_CACHE_DISABLE='true', **environment))
    except subprocess.TimeoutExpired:
        return f'more than {LIMIT} s', []
    took = re.search(r'^([\d.]+ s): ', r.stdout, re.M)
    if not took:
        return f'no result ({r.returncode}) {(r.stdout + r.stderr)[-150:]!r}', []
    return took.group(1), [x.strip() for x in r.stdout.splitlines() if x.startswith(('  of ', 'driver: '))]


def summary(lines, folder, say=print):
    """Lines for the report. `lines`: this start's."""
    known_file = os.path.join(folder, 'slow-shaders.json')
    try:
        with open(known_file) as f:
            known = json.load(f)
    except (OSError, ValueError):
        known = {}
    # A start that ends early has none of their texts: they wait for one that does.
    waiting = list(dict.fromkeys([*known.get('waiting', SEEN), *slow_ones(lines)]))
    texts = {}
    for name in waiting:
        try:
            with open(os.path.join(folder, 'shaders', name)) as f:
                texts[name] = f.read()
        except OSError:
            continue
    new = [n for n in texts if n not in known][:MOST]
    if new:
        say('  Measuring why some shaders took the graphics driver long (at most a few minutes)')
        os.makedirs(os.path.join(folder, 'slow'), exist_ok=True)
        program = os.path.join(folder, 'time_shaders')
        r = subprocess.run(['clang++', '-std=c++20', '-O2', os.path.join(ROOT, 'tests', 'graphics', 'time_shaders.cpp'), '-lvulkan', '-ldl', '-o', program], capture_output=True, text=True)
        if r.returncode:
            return ['[slow] time_shaders.cpp does not compile: ' + r.stderr[:300]]
        jobs = [(n, c) for n in new for c in CHANGES]
        with ThreadPoolExecutor(max(1, (os.cpu_count() or 2) // 2)) as pool:
            results = list(pool.map(lambda j: measure(program, folder, *j), jobs))
        for n in new:
            mine = [(c, r) for (m, c), r in zip(jobs, results) if m == n and r]
            known[n] = [f'[slow] {n}: {counts(texts[n])}', f'[slow] {n}: ' + '; '.join(f'{c}: {r[0]}' for c, r in mine),
                        *(f'[slow] {n} {c}: {x}' for c, r in mine if c in list(CHANGES)[:2] for x in r[1])]
    known['waiting'] = [n for n in waiting if n not in known]
    with open(known_file, 'w') as f:
        json.dump(known, f, indent=1)
    return [x[:1500] for n in texts for x in known.get(n, [])]


if __name__ == '__main__':
    with open(sys.argv[1], encoding='utf-8', errors='replace') as f:
        print('\n'.join(summary(f.read().splitlines(), sys.argv[2])))
