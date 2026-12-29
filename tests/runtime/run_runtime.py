"""The runtime with a small program in place of the game: guest_sdk.c, guest_main.c and guest_plugin.c are compiled for ARM64,
translated by recompiler/generate.py and started by runtime/core. They check memory calls, threads, locks, thread-local variables and
one system service from the guest's side. Then endings that must be reported: a missing function, a crash, a time limit.

Usage: run_runtime.py [--build build/runtime]     needs clang and lld
"""
import argparse
import os
import re
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
sys.path[:0] = [os.path.join(ROOT, 'tests', 'support'), os.path.join(ROOT, 'recompiler')]
import generate  # noqa: E402
import runtime_build  # noqa: E402
from elf2nso import convert  # noqa: E402

MODULES = [('main', 'guest_main'), ('sdk', 'guest_sdk'), ('plugin', 'guest_plugin')]


def tls_option(name, elf):
    at, = struct.unpack_from('<Q', elf, 32)
    size, n = struct.unpack_from('<HH', elf, 54)
    for i in range(n):
        typ, _f, _off, va, _pa, stored, whole, align = struct.unpack_from('<IIQQQQQQ', elf, at + i * size)
        if typ == 7:
            return f'--tls={name}:{va:x}:{stored:x}:{whole:x}:{align:x}'
    raise ValueError('no thread-local segment')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--build', default=os.path.join(ROOT, 'build', 'runtime'))
    a = ap.parse_args()
    build = os.path.abspath(a.build)
    os.makedirs(build, exist_ok=True)
    modules, tls = [], ''
    for name, source in MODULES:
        so = os.path.join(build, name + '.so')
        subprocess.run(['clang', '--target=aarch64-linux-gnu', '-mcpu=cortex-a57', '-mno-outline-atomics', '-O2', '-fPIC', '-shared', '-ffreestanding', '-nostdlib',
                        '-fno-stack-protector', '-fvisibility=hidden', '-w', '-fuse-ld=lld', '-Wl,-z,separate-loadable-segments,-z,max-page-size=0x1000',
                        os.path.join(HERE, source + '.c'), '-o', so], check=True)
        with open(so, 'rb') as f:
            elf = f.read()
        if name == 'plugin':
            tls = tls_option(name, elf)
        modules.append((name, os.path.join(build, name + '.nso')))
        with open(modules[-1][1], 'wb') as f:
            f.write(convert(elf))
    code = os.path.join(build, 'code')
    generate.generate(code, modules, 1, log=lambda s: None)
    c = [f for f in sorted(os.listdir(code)) if f.endswith('.c')]
    objects = [os.path.join(build, f + '.o') for f in c]
    inc = [x for d in runtime_build.INCLUDE for x in ('-I', d)]
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(lambda p: subprocess.run(['clang', '-O1', '-fno-strict-aliasing', '-w', '-march=x86-64-v3', *inc, '-c', os.path.join(code, p[0]), '-o', p[1]],
                                               check=True), zip(c, objects)))
    program = os.path.join(build, 'program')
    runtime_build.link(objects + runtime_build.build(os.path.join(build, 'host')), program)
    files = [p for _n, p in modules]
    bad = 0

    def run(what, options, code, *patterns, times=1):
        nonlocal bad
        for i in range(times):
            r = subprocess.run([program, '--title=0x1234', '--resource=0x600000', '--stack=0x20000', *options, *files], capture_output=True, text=True, timeout=120)
            missing = [p for p in patterns if not re.search(p, r.stderr)]
            if r.returncode != code or missing:
                bad += 1
                print(f'FAILED: {what} (run {i + 1}): ended with {r.returncode}, missing {missing}\n{chr(10).join(x for x in r.stderr.splitlines() if x[:1] != '[' or x.startswith(('[guest]', '[fatal]', '[end]', '[start]')))[-4000:]}')
                return
        print(f'ok: {what}' + (f', {times} times' if times > 1 else ''))
        return r
    r = run('checks from the guest\'s side', [tls], 0, r'guest checks: [1-9]\d{2}', r'guest failures: 0\n', r'ExitProcess', times=20)
    if r:
        print('   ', re.search(r'guest checks: \d+', r.stderr).group())
        order = re.findall(r'\[start\] (nn::init::Start calls its function \d|initialising \w+|__nnmusl_init_dso)', r.stderr)
        if order != ['nn::init::Start calls its function 1', 'initialising sdk', 'nn::init::Start calls its function 2', 'initialising main', '__nnmusl_init_dso']:
            bad += 1
            print('FAILED: order of the start-up', order)
    run('thread-local variables without their description', [], 3, r'\[end\] thread-local variable of plugin used')
    run('a function the runtime lacks', [tls, '--test=1'], 3, r'\[end\] the game needs nvnBootstrapLoader', r'called from main\+0x\w+ \(nnMain')
    run('a memory fault', [tls, '--test=2'], 3, r'\[end\] memory fault at address 7180000000', r'\[fatal\]   in main\+0x\w+ \(nnMain')
    run('a program that hangs', [tls, '--test=3', '--seconds=2'], 4, r'\[end\] still running after 2 seconds', r'\[threads\] thread \d+ .*WaitSynchronization')
    run('a service the runtime lacks', [tls, '--test=4'], 3, r'\[end\] the game opens its files \(fsp-srv command 200\)')
    run('a program that gives up', [tls, '--test=5'], 3, r'\[end\] the program gave up \(svcBreak, reason 0, error 2001-0103 \(0xce01\)\) in sdk\+0x\w+ \(svc_break\+0x\w+\), called from main\+0x\w+ \(nnMain', r'\[last\] thread \d+ system call 0x26\(0, ')
    r = subprocess.run([program, files[1], files[0], files[2]], capture_output=True, text=True)
    if r.returncode != 2 or 'cannot start: main: build' not in r.stderr:
        bad += 1
        print('FAILED: files in the wrong order', r.stderr)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
