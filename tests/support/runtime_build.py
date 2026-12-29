"""Compiles the runtime (runtime/, and the parts of LASRecomp it uses unchanged) with clang. Shared by the runtime's test and by
tests/game/start_game.py, so that neither needs CMake."""
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LAS = os.path.join(ROOT, 'reference', 'LASRecomp', 'runtime')
OWN = ['loader/module_loader.cpp', 'core/dispatch.cpp', 'core/memory.cpp', 'core/system.cpp', 'core/tls.cpp', 'core/host.cpp', 'core/start.cpp',
       'services/filesystem.cpp', 'services/romfs_image.cpp', 'services/saves.cpp',
       'services/modules.cpp', 'services/additions.cpp', 'services/network.cpp', 'services/audio.cpp']
THEIRS = ['kernel.c', 'ipc.c'] + [f'services/{n}.c' for n in ('acc', 'am', 'misc', 'nfp', 'time', 'hid_set')]
INCLUDE = [os.path.join(ROOT, 'runtime', d) for d in ('include', 'loader', 'core')] + [LAS]


def build(folder):
    """Returns the object files. Everything is compiled each time: it takes seconds."""
    os.makedirs(folder, exist_ok=True)
    inc = [x for d in INCLUDE for x in ('-I', d)]
    jobs = []
    for f in OWN:
        jobs.append(['clang++', '-std=c++20', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter', '-c', os.path.join(ROOT, 'runtime', f)])
    for f in THEIRS:  # (its system call entry gets another name: core/dispatch.cpp has ours in front of it)
        jobs.append(['clang', '-std=gnu11', '-D_GNU_SOURCE', '-O2', '-w', '-Drt_svc=las_svc', '-c', os.path.join(LAS, f)])
    for j in jobs:
        if j[-1].endswith('am.c'):  # (services/additions.cpp completes some of its answers)
            j.insert(1, '-Dservice_new=nx_service_new')
        if j[-1].endswith('time.c'):
            j.insert(1, '-Dkernel_create_shared_memory=nx_time_memory')
    objects = [os.path.join(folder, os.path.basename(j[-1]) + '.o') for j in jobs]

    def one(i):
        subprocess.run([*jobs[i], '-g', '-fno-strict-aliasing', '-march=x86-64-v3', *inc, '-o', objects[i]], check=True)
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(one, range(len(jobs))))
    return objects


def link(objects, out):
    with open(out + '.rsp', 'w') as f:
        f.write('\n'.join(f'"{o}"' for o in objects))
    subprocess.run(['clang++', '-fuse-ld=lld', '@' + out + '.rsp', '-lm', '-o', out], check=True)
