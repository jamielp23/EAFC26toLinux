"""Tries to start the translated game on this computer and writes down how far it got.

Run tests/game/run_game.py first: this uses what it compiled. Example:
    .venv/bin/python tests/game/start_game.py ../game
It builds the runtime (seconds), links it with the game's code and runs that for at most a minute. With --window it opens a window,
takes the keyboard and controllers, and goes on for two hours or until the window is closed. The result is
generated/<folder>/start-report.txt: names of functions and services, addresses and counts, and what the game itself prints. Pictures of what the
game shows are in generated/<folder>/pictures, all of them small on one sheet, sheet.png.
"""
import argparse
import ctypes
import json
import os
import platform
import re
import subprocess
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(os.path.dirname(HERE), 'support'), os.path.join(os.path.dirname(os.path.dirname(HERE)), 'recompiler'),
                os.path.join(os.path.dirname(os.path.dirname(HERE)), 'tools', 'analysis')]
import check_shaders  # noqa: E402
import find_fault  # noqa: E402
import generate  # noqa: E402
import more_functions  # noqa: E402
import names  # noqa: E402
import pictures  # noqa: E402
import run_game  # noqa: E402
import runtime_build  # noqa: E402
import slow_shaders  # noqa: E402

# From the game's main.npdm, as reported by tools/analysis: title, system resource size, main thread's stack.
PROCESS = ['--title=0x01004FF021942000', '--resource=0x600000', '--stack=0x100000']
FIRST, LAST = 1500, 4000  # lines of the log to keep


def modules_of(given):
    return [n for n, _p in run_game.find_modules(given[0])] if len(given) == 1 else [m.partition('=')[0] for m in given]


def find_more(names, paths, out):
    """Functions that the translation missed, also those at which the last start stopped. Returns lines for the report."""
    if not os.path.isfile(os.path.join(out, 'modules.json')):
        return []
    try:
        with open(os.path.join(out, 'start.log'), encoding='utf-8', errors='replace') as f:
            last = [x for x in f if x.startswith(('[end] ', '[fatal] '))]
    except OSError:
        last = []
    _changed, lines = more_functions.bring_up_to_date(out, paths, last, run_game.say)
    if any(not os.path.isfile(os.path.join(out, f + '.o')) or os.path.getmtime(os.path.join(out, f + '.o')) <= os.path.getmtime(os.path.join(out, f))
           for f in os.listdir(out) if re.fullmatch(r'more_(\d{4}|table)\.c', f)):
        run_game.say('  Compiling those')
        run_game.compile_all(out, max(1, min(os.cpu_count() or 1, int(run_game.memory_gb() / run_game.MEMORY_PER_JOB))), [*names, 'more'], [])
    return lines


def translate_again(modules, paths, out):
    """If the translator has changed since: translates again and compiles the C files that came out different."""
    try:
        with open(os.path.join(out, 'generator.txt')) as f:
            version = f.read()
    except OSError:
        version = ''
    if version == generate.VERSION or not os.path.isfile(os.path.join(out, 'modules.json')):
        return
    names = modules_of(modules)
    jobs = max(1, min(os.cpu_count() or 1, int(run_game.memory_gb() / run_game.MEMORY_PER_JOB)))
    run_game.say('0/3 The translator has changed: translating again, then compiling what is different')
    marker = os.path.join(out, 'generator.txt')
    generate.generate(out, list(zip(names, paths)), min(jobs, 4), log=lambda s: run_game.say('  ' + s))
    os.replace(marker, marker + '.new')  # (it counts once everything is compiled)
    _objects, compiled, _cpu, failed, _remedies = run_game.compile_all(out, jobs, names, [])
    os.replace(marker + '.new', marker)
    run_game.say(f'  {compiled} files compiled' + (f', {len(failed)} of them failed' if failed else ''))


def card():
    """What can be seen of the graphics card from here: a container has to be given it."""
    try:
        found = sorted(f for f in os.listdir('/dev/dri') if f.startswith(('card', 'render')))
    except OSError:
        return '[vulkan] there is no /dev/dri: the container was made without --device /dev/dri, or there is no graphics card'
    return '[vulkan] /dev/dri: ' + ', '.join(f'{f} ({"may be used" if os.access("/dev/dri/" + f, os.R_OK | os.W_OK) else "may not be used"})' for f in found)


def display_opens():
    """Whether the X server lets this program in. Without its library, the runtime finds out."""
    try:
        x = ctypes.CDLL('libX11.so.6')
    except OSError:
        return True
    x.XOpenDisplay.restype = ctypes.c_void_p
    x.XCloseDisplay.argtypes = [ctypes.c_void_p]
    d = x.XOpenDisplay(None)
    if d:
        x.XCloseDisplay(d)
    return bool(d)


def shortened(lines):
    """The beginning and the end; of what lies between, only what says how the time went."""
    if len(lines) <= FIRST + LAST:
        return lines
    between = [x for x in lines[FIRST:-LAST] if re.match(r'\[still\] |\[speed\] |\[more\] |\[time\] +\d+ s: |\[vulkan\] [\d.]+ s for ', x)]
    return lines[:FIRST] + [f'... {len(lines) - FIRST - LAST - len(between)} lines left out here ...', *between, '...'] + lines[-LAST:]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('modules', nargs='+', metavar='folder, or name=file')
    ap.add_argument('--out', help='where run_game.py put its files, if not in generated/')
    ap.add_argument('--seconds', type=int, help='60, or 7200 with --window')
    ap.add_argument('--romfs', help='the RomFS folder; without it, a folder romfs in or beside the game\'s')
    a, more = ap.parse_known_args()
    window = '--window' in more
    a.seconds = a.seconds or (7200 if window else 60)
    if window and not any(x.startswith('--every=') for x in more):
        more.append('--every=20')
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
    translate_again(a.modules, paths, out)
    more_found = find_more(modules_of(a.modules), paths, out)
    code = [f for f in os.listdir(out) if f.endswith('.c')] if os.path.isdir(out) else []
    missing = [f for f in code if not os.path.isfile(os.path.join(out, f + '.o'))]
    if not code or missing:
        sys.exit(f'{len(missing) or "All"} compiled files are missing. Run tests/game/run_game.py first.')
    if not os.path.isfile('/usr/include/vulkan/vulkan.h'):
        sys.exit('Vulkan is missing. In the container: apt install -y libvulkan-dev mesa-vulkan-drivers vulkan-validationlayers glslang-tools spirv-tools')
    try:
        ctypes.CDLL('libopus.so.0')
    except OSError:
        sys.exit('The sound decoder is missing. In the container: apt install -y libopus0')
    if window:
        try:
            ctypes.CDLL('libSDL2-2.0.so.0')
        except OSError:
            sys.exit('What the window needs is missing. In the container: apt install -y libsdl2-2.0-0')
        if not os.environ.get('DISPLAY') and not os.environ.get('WAYLAND_DISPLAY'):
            sys.exit('There is no display here: the container has to be made for a window, see docs/RUNNING_THE_GAME_CHECK.md, "In a window"')
        if not os.environ.get('WAYLAND_DISPLAY') and not display_opens():
            sys.exit('The desktop refuses the window: its key has changed, as it does when the PC starts anew. Leave the container with exit, then in Konsole:\n'
                     '  cp "$XAUTHORITY" "$HOME/fc26/xauth"\n  podman start -ai fc26-play\nNothing was started, and the last report is still there.')
    run_game.say('1/3 Building the runtime')
    host = runtime_build.build(os.path.join(out, 'runtime'))
    run_game.say('2/3 Linking it with the game (this can take a minute)')
    program = os.path.join(out, 'start')
    compiler = run_game.huge(out, max(1, min(os.cpu_count() or 1, int(run_game.memory_gb() / run_game.MEMORY_PER_JOB))))
    instead, suspects = find_fault.suspects(out, run_game.say)
    suspects = compiler + suspects
    runtime_build.link([instead.get(o, o) for f in sorted(code) for o in [os.path.join(out, f + '.o')]] + host, program)
    run_game.say(f'3/3 Starting the game, for at most {a.seconds} seconds')
    seen = os.path.join(out, 'pictures')
    pictures.empty(seen)
    files = ['--saves=' + os.path.join(out, 'saves'), '--shaders=' + os.path.join(out, 'shaders'), '--pictures=' + seen]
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
    fault = find_fault.looked(lines, out) + find_fault.summary(lines, program, out)
    if any(x.startswith('[busy]') for x in lines):
        run_game.say('  Looking up what the game was busy with (this can take a minute)')
        fault += names.busy(lines, out, names.images(out, paths))
    with open(os.path.join(out, 'modules.json')) as f:
        shaders += [card(), f'[start] {pictures.finish(seen)} pictures of frames kept']
        stats = [m['stats'] for m in json.load(f)]
        shaders.append(f"[start] setjmp is marked in {sum(m.get('setjmp', 0) for m in stats)} places; {sum(m.get('setjmp_pieces', 0) for m in stats)} jumps from there into another piece of the function")
    fault += more_found + suspects
    fault += [x[:900] for x in lines if x.startswith('[pixel]')][:1500]
    fault += [x[:700] for x in lines if x.startswith('[frame]')][:4000]
    fault += [x[:600] for x in lines if x.startswith('[trace]')][:6000]
    lines = [x for x in lines if not x.startswith(('[pixel]', '[frame]', '[trace]'))]
    kept = shortened(lines)
    report = os.path.join(out, 'start-report.txt')
    fault += slow_shaders.summary(lines, out, run_game.say)
    with open(report, 'w', encoding='utf-8') as f:
        f.write('\n'.join([f'The program {ended}; {len(lines)} lines', *shaders, *fault, *(x[:600] for x in kept)]) + '\n')
    end = [x for x in lines if x.startswith(('[end]', '[fatal] '))]
    run_game.say('  ' + (end[-1] if end else f'the program {ended} without a message'))
    run_game.say(f'Finished. The report: {report}')
    stories = [f for f in sorted(os.listdir(seen)) if f.startswith('story-')]
    if stories:
        run_game.say('Where the picture of a frame comes from, step by step: ' + ' '.join(os.path.join(seen, f) for f in stories))
    if os.path.isfile(os.path.join(seen, 'sheet.png')):
        run_game.say(f'What the game showed: {os.path.join(seen, "sheet.png")} (stays on this computer unless you share it)')


if __name__ == '__main__':
    main()
