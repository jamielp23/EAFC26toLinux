"""Turns the pictures that a start of the game leaves (PPM) into PNG files, and makes one sheet with small ones of them all."""
import os
import struct
import zlib

ACROSS, MOST, WIDTH = 4, 32, 480  # the sheet: pictures in a row, in all, and how wide each is at most


def read(path):
    with open(path, 'rb') as f:
        kind, size, top, pixels = f.read().split(b'\n', 3)
    w, h = map(int, size.split())
    if kind != b'P6' or top != b'255' or len(pixels) != w * h * 3:
        raise ValueError(f'{path} is damaged')
    return w, h, pixels


def png(path, w, h, rows):
    part = lambda name, data: struct.pack('>I', len(data)) + name + data + struct.pack('>I', zlib.crc32(name + data))  # noqa: E731
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + part(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                part(b'IDAT', zlib.compress(b''.join(b'\0' + r for r in rows), 3)) + part(b'IEND', b''))


def smaller(w, h, pixels):
    """The mean of every n by n pixels, so that thin lines and small letters stay (what does not fill a square at the edges is left out)."""
    n = max(1, -(-w // WIDTH))
    rows, wide = [], w // n
    for y in range(0, h - n + 1, n):
        row = bytearray(wide * 3)
        for c in range(3):
            parts = [pixels[(y + j) * w * 3 + i * 3 + c:((y + j) * w + wide * n) * 3:n * 3] for j in range(n) for i in range(n)]
            row[c::3] = bytes(v // (n * n) for v in map(sum, zip(*parts)))
        rows.append(bytes(row))
    return rows


def empty(folder):
    """Takes away what an earlier start left."""
    os.makedirs(folder, exist_ok=True)
    for f in os.listdir(folder):
        if f == 'sheet.png' or (f.startswith(('frame-', 'story-')) and f.endswith(('.ppm', '.png'))):
            os.remove(os.path.join(folder, f))


def finish(folder):
    """Returns how many pictures there are."""
    files = sorted(f for f in os.listdir(folder) if f.startswith('frame-') and f.endswith('.ppm'))
    chosen = files if len(files) <= MOST else [files[i * (len(files) - 1) // (MOST - 1)] for i in range(MOST)]
    small, kept = [], 0
    for f in os.listdir(folder):
        if f.startswith('story-') and f.endswith('.ppm'):
            path = os.path.join(folder, f)
            try:
                w, h, pixels = read(path)
                png(path[:-4] + '.png', w, h, [pixels[y * w * 3:(y + 1) * w * 3] for y in range(h)])
            except ValueError:
                pass
            os.remove(path)
    for f in files:
        path = os.path.join(folder, f)
        try:
            w, h, pixels = read(path)
        except ValueError:  # (cut off in the middle of writing)
            os.remove(path)
            continue
        png(path[:-4] + '.png', w, h, [pixels[y * w * 3:(y + 1) * w * 3] for y in range(h)])
        os.remove(path)
        kept += 1
        if f in chosen:
            small.append(smaller(w, h, pixels))
    if small:
        wide, high, rows = max(len(s[0]) for s in small), max(len(s) for s in small), []
        gap = b'\x40' * 12
        for i in range(0, len(small), ACROSS):
            for y in range(high):
                line = gap.join((s[y] if y < len(s) else b'').ljust(wide, b'\x40') for s in small[i:i + ACROSS])
                rows.append(line.ljust((wide + 12) * min(ACROSS, len(small)) - 12, b'\x40'))
            rows += [b'\x40' * len(rows[0])] * 4
        png(os.path.join(folder, 'sheet.png'), len(rows[0]) // 3, len(rows), rows)
    return kept
