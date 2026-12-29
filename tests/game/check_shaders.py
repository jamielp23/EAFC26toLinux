"""Compiles the shaders that a start of the game left in generated/<folder>/shaders to SPIR-V and validates them for Vulkan 1.3.

start_game.py runs this by itself. It needs glslangValidator and spirv-val (Ubuntu: glslang-tools, spirv-tools). Its lines hold counts and
the compiler's messages, no shader code.
"""
import collections
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

STAGES = ('vert', 'frag', 'comp')


def check(path):
    """None if it is good, else what is wrong, worded so that shaders with the same trouble count together."""
    out = path + '.spv'
    r = subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.3', '-S', path.rsplit('.', 1)[1], path, '-o', out], capture_output=True, text=True)
    if r.returncode == 0:
        r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', out], capture_output=True, text=True)
        what = 'not valid SPIR-V: '
    else:
        what = 'not valid GLSL: '
    if os.path.exists(out):
        os.remove(out)
    if r.returncode == 0:
        return None
    lines = [x for x in (r.stdout + r.stderr).splitlines() if 'rror' in x] or ['no message']
    return what + re.sub(r'\d+', 'N', lines[0].replace(path, ''))[:200]


def summary(folder):
    """Lines for the report."""
    files = sorted(f for f in os.listdir(folder) if f.rsplit('.', 1)[-1] in STAGES) if os.path.isdir(folder) else []
    if not files:
        return []
    if not shutil.which('glslangValidator') or not shutil.which('spirv-val'):
        return ['[shaders] not validated: glslang-tools and spirv-tools are not installed']
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        results = list(zip(files, pool.map(lambda f: check(os.path.join(folder, f)), files)))
    lines = []
    for s in STAGES:
        mine = [r for f, r in results if f.endswith('.' + s)]
        if mine:
            lines.append(f'[shaders] {s}: {mine.count(None)} of {len(mine)} translated ones are valid SPIR-V')
    for why, n in collections.Counter(r for _f, r in results if r).most_common(30):
        lines.append(f'[shaders] {n} times {why}')
    return lines


if __name__ == '__main__':
    print('\n'.join(summary(sys.argv[1])))
