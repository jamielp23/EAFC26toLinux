"""The runtime with a small program in place of the game: guest_sdk.c, guest_main.c and guest_plugin.c are compiled for ARM64,
translated by recompiler/generate.py and started by runtime/core. They check memory calls, threads, locks, thread-local variables and
one system service from the guest's side. Then endings that must be reported: a missing function, a crash, a time limit.

Usage: run_runtime.py [--build build/runtime]     needs clang and lld
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from random import Random

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
sys.path[:0] = [os.path.join(ROOT, 'tests', 'support'), os.path.join(ROOT, 'tests', 'game'), os.path.join(ROOT, 'recompiler')]
import check_shaders  # noqa: E402
import draw_shaders  # noqa: E402
import find_fault  # noqa: E402
import generate  # noqa: E402
import more_functions  # noqa: E402
import run_game  # noqa: E402
import runtime_build  # noqa: E402
import window_check  # noqa: E402
from elf2nso import convert, to_nro  # noqa: E402

MODULES = [('main', 'guest_main'), ('sdk', 'guest_sdk'), ('plugin', 'guest_plugin')]


def tls_borders(elf):
    """Compiler options that tell guest_plugin.c where its thread-local parts are."""
    at, = struct.unpack_from('<Q', elf, 32)
    size, n = struct.unpack_from('<HH', elf, 54)
    for i in range(n):
        typ, _f, _off, va, _pa, stored, whole, align = struct.unpack_from('<IIQQQQQQ', elf, at + i * size)
        if typ == 7:
            return [f'-DTDATA={va}', f'-DTDATA_END={va + stored}', f'-DTBSS={va + stored + 7 & ~7}', f'-DTBSS_END={va + whole}']
    raise ValueError('no thread-local segment')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--build', default=os.path.join(ROOT, 'build', 'runtime'))
    a = ap.parse_args()
    build = os.path.abspath(a.build)
    os.makedirs(build, exist_ok=True)
    modules = []

    def compile_guest(so, source, options):
        subprocess.run(['clang', '--target=aarch64-linux-gnu', '-mcpu=cortex-a57', '-mno-outline-atomics', '-O2', '-fPIC', '-shared', '-ffreestanding', '-nostdlib',
                        '-I', build, '-fno-stack-protector', '-fvisibility=hidden', '-w', '-fuse-ld=lld', '-Wl,-z,separate-loadable-segments,-z,max-page-size=0x1000',
                        *options, os.path.join(HERE, source + '.c'), '-o', so], check=True)
        with open(so, 'rb') as f:
            return f.read()
    romfs, saves = os.path.join(build, 'romfs'), os.path.join(build, 'saves')
    for folder in ('some/folder', '.nrr'):
        os.makedirs(os.path.join(romfs, folder), exist_ok=True)
    with open(os.path.join(build, 'draw_shaders.h'), 'w') as f:
        f.write(draw_shaders.header())
    for name, source in MODULES:
        so = os.path.join(build, name + '.so')
        elf = compile_guest(so, source, [])
        if name == 'plugin':
            borders = tls_borders(elf)
            elf = compile_guest(so, source, borders)
            assert tls_borders(elf) == borders, 'the thread-local parts moved'
        nso = convert(elf)
        modules.append((name, os.path.join(build, name + '.nso')))
        with open(modules[-1][1], 'wb') as f:
            f.write(nso)
        if name == 'plugin':
            with open(os.path.join(romfs, 'some', 'plugin.nro'), 'wb') as f:
                f.write(to_nro(nso))
    for path, data in (('some/folder/numbers.bin', bytes((i * 7 >> 3) & 255 for i in range(100001))), ('.hidden', b'x'), ('a', b''),
                       ('.nrr/list.nrr', b'NRR'), ('.DS_Store', b'junk'), ('some/._a', b'junk')):
        with open(os.path.join(romfs, path), 'wb') as f:
            f.write(data)
    for folder in (saves, saves + '-2'):
        shutil.rmtree(folder, ignore_errors=True)
    code = os.path.join(build, 'code')
    generate.generate(code, modules, 1, log=lambda s: None)
    for f in os.listdir(code):  # (what an earlier run of this test found afterwards)
        if f.startswith('more'):
            os.remove(os.path.join(code, f))
    c = [f for f in sorted(os.listdir(code)) if f.endswith('.c')]
    objects = [os.path.join(build, f + '.o') for f in c]
    inc = [x for d in runtime_build.INCLUDE for x in ('-I', d)]
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(lambda p: subprocess.run(['clang', *run_game.CFLAGS, *inc, '-c', os.path.join(code, p[0]), '-o', p[1]],
                                               check=True), zip(c, objects)))
    program = os.path.join(build, 'program')
    host = runtime_build.build(os.path.join(build, 'host'))
    runtime_build.link(objects + host, program)
    files, made = [p for _n, p in modules], program
    bad, numbers = 0, []

    # Our RomFS image against LASRecomp's, for trees of all shapes without names that begin with a dot
    compare = os.path.join(build, 'romfs_compare')
    subprocess.run(['clang', '-w', '-O2', '-D_GNU_SOURCE', '-I', runtime_build.LAS, '-c', os.path.join(runtime_build.LAS, 'romfs_build.c'), '-o', compare + '.o'], check=True)
    subprocess.run(['clang++', '-std=c++20', '-O2', '-I', runtime_build.LAS, os.path.join(HERE, 'romfs_compare.cpp'), os.path.join(ROOT, 'runtime', 'services', 'romfs_image.cpp'),
                    compare + '.o', '-o', compare], check=True)
    random, trees = Random(26), os.path.join(build, 'trees')
    shutil.rmtree(trees, ignore_errors=True)
    for count in (1, 2, 3, 18, 19, 40, 306, 1000):
        tree = os.path.join(trees, str(count))
        folders = [tree] + [os.path.join(tree, *(random.choice(('NX', 'ui', 'a b', 'Superbundle', 'x' * 40, 'é')) + str(random.randrange(4)) for _ in range(random.randrange(1, 5))))
                            for _ in range(count // 4)]
        for f in folders:
            os.makedirs(f, exist_ok=True)
        for i in range(count):
            with open(os.path.join(random.choice(folders), random.choice('aAzZ_é') + 'n' * random.randrange(9) + f'{i}.toc'), 'wb') as f:
                f.write(bytes(random.randrange(70)))
        r = subprocess.run([compare, tree], capture_output=True, text=True)
        if r.returncode or not r.stdout.startswith(f'{count} files'):
            bad += 1
            print(f'FAILED: RomFS image of {count} files: {r.stdout}{r.stderr}')
    print('RomFS images compared with LASRecomp\'s: 8')

    shaders = os.path.join(build, 'shaders')

    def start(options, saves=saves, shaders=shaders, program=program):
        return subprocess.run([program, '--title=0x1234', '--resource=0x600000', '--stack=0x20000', '--romfs=' + romfs, '--saves=' + saves, '--shaders=' + shaders, *options, *files], capture_output=True, text=True, timeout=120)
    early = {}  # endings that were run ahead, two at a time, each with folders of its own

    def saved(r):
        return [int(n) for n in re.findall(r'save number: (\d+)', r.stderr)]

    def run(what, options, code, *patterns, times=0, program=program):
        """With times: two at once, each a chain of so many starts that go on with their own saves; the last result, or None if one was wrong."""
        nonlocal bad

        def chain(k):
            where = [saves, saves + '-2'][k], [shaders, shaders + '-2'][k]
            return [start(options, *where) for _ in range(times)]
        if times:
            with ThreadPoolExecutor(2) as pool:
                results = list(pool.map(chain, (0, 1)))
            for one in results:
                numbers.append([n for r in one for n in saved(r)])
            results = results[1] + results[0]
        else:
            results = [early[options[0]] if options and options[0] in early and program == made else start(options, program=program)]
        for i, r in enumerate(results):
            missing = [p for p in patterns if not re.search(p, r.stderr)]
            if r.returncode != code or missing:
                bad += 1
                print(f'FAILED: {what} (run {i + 1}): ended with {r.returncode}, missing {missing}\n{chr(10).join(x for x in r.stderr.splitlines() if x[:1] != '[' or x.startswith(('[guest]', '[fatal]', '[end]', '[start]')))[-4000:]}')
                return
        print(f'ok: {what}' + (f', {len(results)} times' if times else ''))
        return r
    r = run('checks from the guest\'s side', ['--press=0.1:A,900+10:PLUS'], 0, r'A went down: 1\n', r'\[pad\] at 0 s: A\n', r'guest checks: [1-9]\d{2}', r'guest failures: 0\n', r'ExitProcess', r'the game cannot open missing:/file: 2002-0001\n', r'command 8 failed for a path that cannot be used: 2002-6002\n',
            r'command draw: 200\n', r'3 command lists run, 12 frames shown \(nothing is drawn\)', r'frag: 2 different ones, 1 translated', r'code begins 0x100 bytes in\n', r'comp: 3 different ones, 2 translated', r'places in c2 for comp SUST: 1c\n', r'places used for textures, by stage: 0 5 0 0 0 0\n', r'places used for images, by stage: 0 0 0 0 0 1\n', r'named by a register:  SUST \(c2\[\]\|c3\[\]\) x1\n', r'TLD of a kind not handled \(dimension 0, array 0, offsets 0, samples 1\)', r'geom: 1 different ones, 0 translated',
            r'not translated, 1 times: cset\n', r'1 virtual memory pools, 2 pieces given memory, 1 without', r'another format: 37as56x1 37as57x1 37as58x1 37as59x1 37as60x1\n', times=10)
    if r:
        print('   ', re.search(r'guest checks: \d+', r.stderr).group())
        order = re.findall(r'\[start\] (nn::init::Start calls its function \d|initialising \w+|__nnmusl_init_dso)', r.stderr)
        if order != ['nn::init::Start calls its function 1', 'initialising sdk', 'nn::init::Start calls its function 2', 'initialising main', '__nnmusl_init_dso', 'initialising plugin']:
            bad += 1
            print('FAILED: order of the start-up', order)
    lines = check_shaders.summary(shaders)
    if lines != ['[shaders] frag: 1 of 1 translated ones are valid SPIR-V', '[shaders] comp: 2 of 2 translated ones are valid SPIR-V']:
        bad += 1
        print('FAILED: shader check:', lines)
    for f in (x for x in os.listdir(shaders) if x != 'compiled'):  # spoilt, it must be noticed
        with open(os.path.join(shaders, f), 'a') as h:
            h.write('nonsense')
    lines = check_shaders.summary(shaders)
    if len(lines) != 3 or ' 0 of 1 ' not in lines[0] or ' 0 of 2 ' not in lines[1] or '3 times not valid GLSL' not in lines[2]:
        bad += 1
        print('FAILED: shader check with a bad shader:', lines)
    if numbers != [list(range(10))] * 2:
        bad += 1
        print('FAILED: saves did not last from run to run, or kept what was not committed:', numbers)
    # The program ends in the middle of a commit: what was being committed must be there the next time.
    cache = os.path.join(saves, 'cache-3')
    shutil.rmtree(os.path.join(cache, '0'))
    os.makedirs(os.path.join(cache, '_', 'half'))
    run('a save after an interrupted commit', [], 0, r'save number: 999\n', r'guest failures: 0\n')
    endings = [f'--test={i}' for i in (1, 2, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14)]  # (not those with a time limit)
    own = [os.path.join(build, 'endings', x[2:]) for x in endings]
    shutil.rmtree(os.path.join(build, 'endings'), ignore_errors=True)
    with ThreadPoolExecutor(2) as pool:
        early.update(zip(endings, pool.map(lambda x, d: start([x], os.path.join(d, 'saves'), os.path.join(d, 'shaders')), endings, own)))
    run('thread-local variables without their description', ['--test=6'], 3, r'\[end\] thread-local variable of plugin used')
    run('a function the runtime lacks', ['--test=1'], 3, r'called nvnNotThere\(1, .*\) from main\+0x\w+ \(nnMain', r'\[end\] the game needs nvnNotThere', r'called from main\+0x\w+ \(nnMain')
    run('a memory fault', ['--test=2'], 3, r'\[end\] memory fault at address 7180000000', r'\[fatal\]   in main\+0x\w+ \(nnMain')
    for what, option, wanted in (('the place of a crash in the game', '--test=8', ['in the game, f_[0-9a-f]+', r'crashed: .*ea = x\[(\d+)\] \+ 0x2; .*LD16\(ea\).*', r'.*before: .*LD64\(ea\); x\[(\d+)\] = .*']),
                                 ('the place of a crash in the runtime', '--test=9', [r'in the runtime, hle_nvnTextureGetWidth at objects\.c:\d+', r'in the runtime, .*miss.* at dispatch\.cpp:\d+', 'called from the game, f_[0-9a-f]+']),
                                 ('the place of a crash in a library', '--test=10', ['in a library of the system', r'in the runtime, .*miss.* at dispatch\.cpp:\d+', 'called from the game, f_[0-9a-f]+'])):
        r = run(what, [option], 3, r'memory fault at address')
        lines = find_fault.summary(r.stderr.splitlines(), program, os.path.join(build, 'code')) if r else []
        # What stands in for it when no line of the C file belongs to the place: the machine instruction
        at = re.search(r'\[fatal\]   place (0x[0-9a-f]+)', r.stderr if r else '')
        begins = max((x[1] for x in find_fault.symbols(program) if at and x[1] <= int(at.group(1), 16) < x[1] + x[2]), default=0)
        if (begins and not re.match(r'crashed, machine: [0-9a-f]+: \w+', find_fault.machine(program, begins, int(at.group(1), 16))[-1])) or not re.search(r'\[fatal\]   (read|writ)ing\n\[fatal\]   host ax ', r.stderr if r else ''):
            bad += 1
            print('FAILED: the machine instruction of a crash')
        print('\n'.join('    ' + x for x in lines))
        if len(lines) < len(wanted) or not all(re.fullmatch(re.escape('[place] ') + w, x) for w, x in zip(wanted, lines)):
            bad += 1
            print(f'FAILED: {what}')
    # A function whose crash no line explained: the next start has its file without the optimiser, works as before and names the operation
    crash = start(['--test=8'], os.path.join(build, 'suspect', 'saves'), os.path.join(build, 'suspect', 'shaders'))
    name = next(re.search(r'f_[0-9a-f]+', x).group() for x in find_fault.summary(crash.stderr.splitlines(), program, code) if 'in the game, ' in x)
    folder = os.path.join(build, 'suspect-code')
    shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(folder)
    file = find_fault.file_of(name, code)
    shutil.copy(os.path.join(code, file), folder), shutil.copy(os.path.join(build, file + '.o'), folder)
    known = find_fault.SUSPECTS, run_game.HUGE_JUMPS
    find_fault.SUSPECTS, run_game.HUGE_JUMPS = {name: ([], '13')}, 1 << 30  # (the test's function is a big one)
    instead, lines = find_fault.suspects(folder)
    find_fault.SUSPECTS, run_game.HUGE_JUMPS = known
    plain = os.path.join(build, 'plain')
    runtime_build.link([instead.get(os.path.join(folder, os.path.basename(o)), o) for o in objects] + runtime_build.build(os.path.join(build, 'host')), plain)
    own = os.path.join(build, 'suspect', 'saves-2'), os.path.join(build, 'suspect', 'shaders-2')
    whole, again = start(['--press=0.1:A,900+10:PLUS'], *own, plain), start(['--test=8'], *own, plain)
    lines += find_fault.summary(again.stderr.splitlines(), plain, folder)
    text = '\n'.join(lines)
    if len(instead) != 1 or whole.returncode or 'guest failures: 0\n' not in whole.stderr or not re.search(r'without the optimiser\n.* calls of setjmp', text) or not re.search(r'in the game, ' + name + r'\n\[place\] crashed: .*ea = x\[\d+\] \+ 0x2; .*LD16', text):
        bad += 1
        print('FAILED: a function without the optimiser')
    # Which registers point into the program
    table = find_fault.symbols(program)
    at = next(x for x in table if x[0] == 'hle_nvnTextureGetWidth')
    text = find_fault.pointers([f'[fatal] memory fault at address 1, host code {0x5000 + 0x100:x}', f'[fatal]   host 8 0 9 10 10 20 11 7 12 1 13 {at[1] + 3 + 0x5000:x} 14 0 15 0'], table, 0x100)
    if len(text) != 1 or 'register 13 holds a place in the program: hle_nvnTextureGetWidth+0x3 ' not in text[0]:
        bad += 1
        print('FAILED: registers that point into the program:', text)
    print('\n'.join('    ' + x for x in lines))
    r = run('a copy without an address', ['--test=13'], 0, r'left out: 0x24 bytes from 0 to 0x\w+ \(buffer "some buffer" of 0x200 bytes, \+0x10\)', r'\[nvn\]   called nvnBufferSetDebugLabel', r'another one: 0x40 bytes from 0x82c800 to 0x\w+ \(buffer "some buffer"', r'ATTENTION: 2 copies')
    lines = find_fault.looked(r.stderr.splitlines(), os.path.join(build, 'code')) if r else []
    print('\n'.join('    ' + x for x in lines))
    if not re.search(r'its own argument\n\[look\] passed on by the call before 0x\w+\n(.*\n)*.*before: .*ea = x\[\d+\] \+ 0x8; .*LD64\(ea\)', '\n'.join(lines)):
        bad += 1
        print('FAILED: who asked for a copy without an address')
    run('longjmp to a function that has returned', ['--test=14'], 3, r'\[end\] longjmp to a place that is not known')
    run('virtual memory from nowhere', ['--test=12'], 3, r'does not fit [0-9a-f]+: pool 1234, 0 -> 0, 10000 bytes', r'\[end\] a request for virtual graphics memory')
    # Functions that the translation misses: the longer search finds one, the place where a start stopped tells of the other. Nothing is compiled anew.
    stops = r'\[end\] no function at main\+0x\w+ \(called from main\+0x'
    r = run('a function that was not found', ['--test=15'], 3, stops)
    more_functions.KNOWN = {}
    for option, code_, want in (('--test=15', 0, r'hidden functions: 1500\n'), ('--test=16', 3, stops), ('--test=16', 0, r'hidden functions: 1517\n')):
        changed, lines = more_functions.bring_up_to_date(code, files, r.stderr.splitlines() if r and '16' in option and want != stops else [], lambda s: None)
        c = [f for f in sorted(os.listdir(code)) if re.fullmatch(r'more_\w+\.c', f)]
        for f in c:
            subprocess.run(['clang', *run_game.CFLAGS, *inc, '-c', os.path.join(code, f), '-o', os.path.join(build, f + '.o')], check=True)
        again = os.path.join(build, 'program-more')
        runtime_build.link(objects + host + [os.path.join(build, f + '.o') for f in c], again)
        r = run(f'functions found afterwards, {option}', [option], code_, want, r'\[more\] main\+0x\w+ .*was called: one of', program=again)
    print('\n'.join('    ' + x for x in lines))
    if not changed or more_functions.bring_up_to_date(code, files, [], lambda s: None)[0] or ' main+0x' not in ' '.join(lines) or '(new)' not in ' '.join(lines):
        bad += 1
        print('FAILED: the search for more functions', changed, lines)
    # The graphics: once with the program's memory used in place, once with copies of it
    for way in ('checked', 'copied'):
        drawn = os.path.join(build, 'drawn-' + way)
        shutil.rmtree(drawn, ignore_errors=True)
        os.makedirs(drawn)
        r = run(f'drawing, memory {way}', ['--test=20', '--draw=' + way, '--pictures=' + drawn, '--look=165,186+1700,900', '--story=1'], 0,
                r'\[pixel\] 165,186 in 64x32 format 0x25: \w{8} -> ff0000ff, shader \w+\.frag, blend off .*, channels f\n', r'\[pixel\] 165,186 in 64x32 .* blend on 6 2 1 2 1 1, channels f\n', r'guest checks: [1-9]\d{2}', r'guest failures: 0\n', r'\[vulkan\] \d+ draws, [1-9]\d* computations', 'ExitProcess', r'fourth byte of textures by format; 25: ',
                r'(?s)^((?!validation:).)*$', r'access to memory that is not bound, 4 bytes at 1200000000000', r'through an address in memory: ' + ('1611526157' if way == 'checked' else '0') + '\n',
                r'\[frame\]   colour 0 t\d+ \(64x32 29\): .*not numbers 100%', r'\[trace\] \w+\.frag; sees c3 100 bytes at ', r'\[trace\]     gives r0 nan r1 0 r2 0\.5 r3 1\n',
                r'\[trace\]     r0 = nan: a\+b of r7 nan, c3\[0\] 1\n\[trace\]       r7 = nan: a\*b of r5 inf, r6 0   <- begins here\n\[trace\]         r5 = inf: 1/a of r4 0   <- begins here\n\[trace\]           r4 = 0: as it is of c3\[0x40\] 0\n',
                r'\[trace\] \w+\.comp gives no number for the first time, at its computation 3, in frame \d+; sees c3 80 bytes at \w+,\n\[trace\]   ran 8 times\n\[trace\]   run 1, \d+ steps\n\[trace\]     gives r12 nan r13 0',
                r'\[trace\] \w+\.comp writes to a few texels: 3 computations followed, until it gave no number',
                r'counted through an address in memory: ' + ('172' if way == 'checked' else '100') + '\n', r'\[vulkan\] \d+\.\d s for building pipelines, [1-9]\d* times',
                *([r'\[vulkan\] [1-9]\d* pipelines of earlier starts were built ahead, in \d', r'[1-9]\d* of the pipelines were built ahead'] if way == 'copied' else []))
        name = os.path.join(drawn, 'frame-000001.ppm')
        if not r or not os.path.exists(name):
            bad += 1
            print('FAILED: no picture')
        else:
            with open(name, 'rb') as f:
                data = f.read()
            if data[:13] != b'P6\n64 32\n255\n' or data[13:16] != b'\xff\0\0' or data[-3:] != b'\0\0\xff':
                bad += 1
                print('FAILED: the picture', data[:20], data[-3:])
    wrong = window_check.check([program, '--title=0x1234', '--resource=0x600000', '--stack=0x20000', '--romfs=' + romfs, '--saves=' + saves, '--shaders=' + shaders, '--test=21', '--draw=checked', '--seconds=100', *files])
    bad += bool(wrong)
    print(f'FAILED: the window: {wrong}' if wrong else 'ok: a window with a keyboard')
    run('an object that is too small', ['--test=11'], 3, r'\[end\] nvnMultisampleStateSetDefaults wrote over the frame of its caller, ')
    run('a program that hangs', ['--test=3', '--seconds=2'], 4, r'\[end\] still running after 2 seconds', r'\[threads\] thread \d+ .*WaitSynchronization')
    run('a picture that stands still', ['--test=7', '--seconds=6', '--tick=1'], 4, r'\[time\]   \d s: 0 frames', r'\[still\] \d+ looks at \d+ threads', r'\[still\] thread \d+: \d{2,} main\+0x\w+ \(nnMain')
    run('a loop without system calls', ['--test=7', '--seconds=2'], 4, r'main thread, look 3:\n(\[fatal\]   in .*\n)*\[fatal\]   in main\+0x\w+ \(nnMain', r'\[busy\] thread \d+: \d{2,} main\+0x\w+ \(nnMain', r'\[messages\] fsp-srv command \d+: \d+, the last at 0 s -> ', r'\[end\] still running after 2 seconds')
    run('a service the runtime lacks', ['--test=4'], 3, r'\[end\] the game uses fsp-srv command 9999', r'message to fsp-srv: command 9999 -> no answer\n',
        r'message to fsp-srv: command 62 -> ok\n', r'message to fsp-srv: command 34 -> 2002-1002\n',
        r'message to nifm:u: command 5 -> ok\n', r'message to IGeneralService: command 15 -> 2110-1111\n')
    run('a program that gives up', ['--test=5'], 3, r'\[end\] the program gave up \(svcBreak, reason 0, error 2001-0103 \(0xce01\)\) in sdk\+0x\w+ \(svc_break\+0x\w+\), called from main\+0x\w+ \(nnMain', r'\[last\] thread \d+ system call 0x26\(0, ')
    r = subprocess.run([program, files[1], files[0], files[2]], capture_output=True, text=True)
    if r.returncode != 2 or 'cannot start: main: build' not in r.stderr:
        bad += 1
        print('FAILED: files in the wrong order', r.stderr)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
