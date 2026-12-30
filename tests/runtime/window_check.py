"""Opens the runtime's window on a display of its own (Xvfb), compares what it shows and presses keys, as a person would."""
import ctypes
import os
import re
import shutil
import struct
import subprocess
import tempfile
import time

W, H = 1000, 720  # smaller than the window is made: the picture is to follow


def screen(path):
    """Xvfb's memory in the format of xwd: returns a function from a place to its colour."""
    with open(path, 'rb') as f:
        data = f.read()
    size, _version, _kind, _depth, _w, _h = struct.unpack_from('>6I', data)
    order, line, colours = struct.unpack_from('>I', data, 28)[0], struct.unpack_from('>I', data, 48)[0], struct.unpack_from('>I', data, 76)[0]
    start = size + colours * 12
    return lambda x, y: struct.unpack_from('>I' if order else '<I', data, start + y * line + x * 4)[0] & 0xFFFFFF


def until(what, seconds=30):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        got = what()
        if got:
            return got
        time.sleep(0.1)
    return None


def check(command):
    """command: the test program with everything but --window. Returns what is wrong, or ''."""
    if not shutil.which('Xvfb'):
        return 'Xvfb is missing: install xvfb'
    folder = tempfile.mkdtemp()
    r, w = os.pipe()
    x = subprocess.Popen(['Xvfb', '-displayfd', str(w), '-screen', '0', f'{W}x{H}x24', '-fbdir', folder], pass_fds=[w], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    os.close(w)
    log, p = os.path.join(folder, 'log'), None
    try:
        name = ':' + os.read(r, 16).decode().strip()
        with open(log, 'wb') as f:
            p = subprocess.Popen([*command, '--window'], env={**os.environ, 'DISPLAY': name, 'SDL_VIDEODRIVER': 'x11'}, stdin=subprocess.DEVNULL, stdout=f, stderr=f)
        seen = lambda: open(log, errors='replace').read()  # noqa: E731
        memory = os.path.join(folder, 'Xvfb_screen0')

        def shown():  # red above and to the left, blue below and to the right (guest_drawing.c, part 9), black around it
            at = screen(memory)
            return [at(x, y) for x, y in ((200, 200), (800, 560), (500, 20), (500, 700))] == [0xFF0000, 0x0000FF, 0, 0]
        if not until(lambda: shown() or p.poll() is not None) or p.poll() is not None:
            at = screen(memory)
            return f'the window does not show the picture: {[hex(at(x, y)) for x, y in ((200, 200), (800, 560), (500, 20), (500, 700))]}\n{[x for x in seen().splitlines() if x[:5] in ("[wind", "[end]", "[fata", "[gues")] or seen()[-2500:]}'
        xlib, test = ctypes.CDLL('libX11.so.6'), ctypes.CDLL('libXtst.so.6')
        xlib.XOpenDisplay.restype = ctypes.c_void_p
        display = ctypes.c_void_p(xlib.XOpenDisplay(name.encode()))

        def press(symbol, *want):
            code = xlib.XKeysymToKeycode(display, ctypes.c_ulong(symbol))
            for down in (1, 0):
                test.XTestFakeKeyEvent(display, code, down, 0)
                xlib.XFlush(display)
                time.sleep(0.2)
            return until(lambda: all(re.search(x, seen()) for x in want), 10)
        for symbol, want in ((ord('l'), r'pressed: 1\n'), (0xFF51, r'pressed: 4096\n'), (ord('w'), r'pressed: 131072\n')):  # A; the left arrow; the left stick, up
            if not press(symbol, want):
                return f'a key did not arrive ({want}):\n{seen()[-1500:]}'
        if not re.search(r'stick up: 32767\n', seen()) or not re.search(r'\[pad\] by hand at [\d.]+ s: A\n', seen()):
            return f'the stick or the note about it is lacking:\n{seen()[-1500:]}'
        press(ord('p'), 'ExitProcess')
        code = p.wait(30)
        if code or 'validation:' in seen() or not re.search(r'\[window\] [1-9]\d* pictures shown, 0 not\n', seen()):
            return f'ended with {code}:\n{seen()[-3000:]}'
        return ''
    finally:
        for one in (p, x):
            if one and one.poll() is None:
                one.kill()
                one.wait()
        shutil.rmtree(folder, ignore_errors=True)
