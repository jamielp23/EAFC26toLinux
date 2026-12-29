"""Tries to start the translated game on this computer and writes down how far it got.

Run tests/game/run_game.py first: this uses what it compiled. Example:
    .venv/bin/python tests/game/start_game.py ../game
It builds the runtime (seconds), links it with the game's code and runs that for at most a minute. No window opens yet. The result is
generated/<folder>/start-report.txt: names of functions and services, addresses and counts, and what the game itself prints.
"""
import argparse
import os
import platform
import subprocess
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(os.path.dirname(HERE), 'support')]
import check_shaders  # noqa: E402
import find_fault  # noqa: E402
import run_game  # noqa: E402
import runtime_build  # noqa: E402

# From the game's main.npdm, as reported by tools/analysis: title, system resource size, main thread's stack.
PROCESS = ['--title=0x01004FF021942000', '--resource=0x600000', '--stack=0x100000']
FIRST, LAST = 1500, 1500  # lines of the log to keep


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('modules', nargs='+', metavar='folder, or name=file')
    ap.add_argument('--out', help='where run_game.py put its files, if not in generated/')
    ap.add_argument('--seconds', type=int, default=60)
    ap.add_argument('--romfs', help='the RomFS folder; without it, a folder romfs in or beside the game\'s')
    a, more = ap.parse_known_args()
    if platform.system() != 'Linux' or platform.machine() != 'x86_64':
        sys.exit('This needs x86-64 Linux.')
    if len(a.modules) == 1 and os.path.isdir(a.modules[0]):
        paths = [p for _n, p in run_game.find_modules(a.modules[0])]
        out = a.out or os.path.join(run_game.ROOT, 'generated', os.path.basename(os.path.abspath(a.modules[0])))
    else:
        paths, out = [m.partition('=')[2] for m in a.modules], a.out
        if not out or not all(os.path.isfile(p) for p in paths):
            ap.error('not a folder; name=file needs existing files and --out')
    out = os.path.abspath(out)
    romfs = a.romfs
    if not romfs and os.path.isdir(a.modules[0]):
        near = [os.path.join(a.modules[0], 'romfs'), os.path.join(os.path.dirname(os.path.abspath(a.modules[0])), 'romfs')]
        romfs = next((p for p in near if os.path.isdir(p)), None)
    if romfs and not os.path.isdir(romfs):
        ap.error(f'{romfs} is not a folder')
    code = [f for f in os.listdir(out) if f.endswith('.c')] if os.path.isdir(out) else []
    missing = [f for f in code if not os.path.isfile(os.path.join(out, f + '.o'))]
    if not code or missing:
        sys.exit(f'{len(missing) or "All"} compiled files are missing. Run tests/game/run_game.py first.')
    run_game.say('1/3 Building the runtime')
    host = runtime_build.build(os.path.join(out, 'runtime'))
    run_game.say('2/3 Linking it with the game (this can take a minute)')
    program = os.path.join(out, 'start')
    runtime_build.link([os.path.join(out, f + '.o') for f in sorted(code)] + host, program)
    run_game.say(f'3/3 Starting the game, for at most {a.seconds} seconds')
    files = ['--saves=' + os.path.join(out, 'saves'), '--shaders=' + os.path.join(out, 'shaders')]
    if romfs:
        files.append('--romfs=' + os.path.abspath(romfs))
    else:
        run_game.say('  No romfs folder found: the game will stop when it opens its files')
    log = os.path.join(out, 'start.log')
    with open(log, 'wb') as f:
        try:
            r = subprocess.run([program, *PROCESS, *files, f'--seconds={a.seconds}', *more, *map(os.path.abspath, paths)], stdin=subprocess.DEVNULL, stdout=f, stderr=f,
                               cwd=out, timeout=a.seconds + 90)
            ended = f'ended with {r.returncode}'
        except subprocess.TimeoutExpired:
            ended = 'did not end in time'
    with open(log, encoding='utf-8', errors='replace') as f:
        lines = f.read().splitlines()
    shaders = check_shaders.summary(os.path.join(out, 'shaders'))
    if any(x.startswith(('[fatal]   place ', '[look] ')) for x in lines):
        run_game.say('  Something went wrong: looking for the place (this can take a minute)')
    fault = find_fault.looked(lines, program, out) + find_fault.summary(lines, program, out)
    kept = lines if len(lines) <= FIRST + LAST else lines[:FIRST] + [f'... {len(lines) - FIRST - LAST} lines left out ...'] + lines[-LAST:]
    report = os.path.join(out, 'start-report.txt')
    with open(report, 'w', encoding='utf-8') as f:
        f.write('\n'.join([f'The program {ended}; {len(lines)} lines', *shaders, *fault, *(x[:600] for x in kept)]) + '\n')
    end = [x for x in lines if x.startswith(('[end]', '[fatal] '))]
    run_game.say('  ' + (end[-1] if end else f'the program {ended} without a message'))
    run_game.say(f'Finished. The report: {report}')


if __name__ == '__main__':
    main()
