"""Inventory of a folder of game files: names, sizes, SHA-256, types, container listings, completeness.

Reads only. Nothing is decrypted and no key is used or looked for: an encrypted NCA is listed as encrypted and
left alone. An NCA is named after the first half of its own SHA-256, so a complete, undamaged one can be told
without opening it.

Usage: inventory.py <folder> [--json out.json] [--no-hash]
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys

CHUNK = 1 << 22


def sha256(f, off, size):
    h = hashlib.sha256()
    f.seek(off)
    while size:
        b = f.read(min(CHUNK, size))
        if not b:
            return None  # shorter than its container says
        h.update(b)
        size -= len(b)
    return h.hexdigest()


def pfs0(f, base=0):
    """Entries of a PFS0 partition (an NSP): [(name, absolute offset, size)]."""
    f.seek(base)
    magic, count, strings, _ = struct.unpack('<4sIII', f.read(16))
    if magic != b'PFS0' or count > 100000 or strings > 1 << 26:
        raise ValueError('not a PFS0 container')
    entries, names = f.read(24 * count), f.read(strings)
    if len(entries) != 24 * count or len(names) != strings:
        raise ValueError('truncated PFS0 header')
    data = base + 16 + 24 * count + strings
    out = []
    for i in range(count):
        off, size, name, _ = struct.unpack_from('<QQII', entries, i * 24)
        out.append((names[name:names.index(0, name)].decode('utf-8', 'replace'), data + off, size))
    return out


def kind(f, off, size, name):
    f.seek(off)
    head = f.read(min(size, 0x220))
    if head[:4] == b'PFS0':
        return 'NSP / PFS0 container'
    if head[:4] == b'NSO0':
        return 'NSO executable'
    if head[:4] == b'META':
        return 'NPDM process metadata'
    if head[0x100:0x104] == b'HEAD':
        return 'XCI card image'
    low = name.lower()
    if low.endswith('.nca'):
        return 'NCA (plain header)' if head[0x200:0x203] == b'NCA' else 'NCA (encrypted)'
    return {'.ncz': 'NCZ (compressed NCA)', '.tik': 'ticket', '.cert': 'certificate'}.get(os.path.splitext(low)[1], 'file')


def describe(f, name, off, size, file_size, hashing):
    e = {'name': name, 'size': size, 'type': kind(f, off, size, name), 'complete': off + size <= file_size}
    m = re.fullmatch(r'([0-9a-f]{32})(\.cnmt)?\.nca', name.lower())
    if hashing and e['complete']:
        e['sha256'] = sha256(f, off, size)
        if m:
            e['name_matches_hash'] = e['sha256'].startswith(m.group(1))
    return e


def inventory(root, hashing=True):
    out = []
    for folder, dirs, files in os.walk(root):
        dirs.sort()
        for name in sorted(files):
            if name == '.DS_Store':
                continue
            path = os.path.join(folder, name)
            size = os.path.getsize(path)
            with open(path, 'rb') as f:
                e = describe(f, name, 0, size, size, hashing)
                e['path'] = os.path.relpath(path, root)
                if e['type'].startswith('NSP'):
                    try:
                        e['contents'] = [describe(f, n, o, s, size, hashing) for n, o, s in pfs0(f)]
                        e['complete'] = all(c['complete'] for c in e['contents'])
                    except (ValueError, struct.error) as err:
                        e['complete'], e['error'] = False, str(err)
            out.append(e)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder')
    ap.add_argument('--json')
    ap.add_argument('--no-hash', action='store_true')
    a = ap.parse_args()
    if not os.path.isdir(a.folder):
        sys.exit(f'{a.folder}: no such folder')
    items = inventory(a.folder, not a.no_hash)

    def show(e, indent=''):
        notes = [] if e['complete'] else ['INCOMPLETE']
        if 'name_matches_hash' in e:
            notes.append('hash ok' if e['name_matches_hash'] else 'HASH MISMATCH')
        print(f"{indent}{e.get('path', e['name'])}  {e['size']:,}  {e['type']}  {e.get('sha256', '')[:16]}  {' '.join(notes)}")
        for c in e.get('contents', []):
            show(c, indent + '    ')
    for e in items:
        show(e)
    if not items:
        print('no files')
    if a.json:
        os.makedirs(os.path.dirname(os.path.abspath(a.json)), exist_ok=True)
        with open(a.json, 'w') as f:
            json.dump(items, f, indent=1)


if __name__ == '__main__':
    main()
