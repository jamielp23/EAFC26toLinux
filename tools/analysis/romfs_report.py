"""Profile of a RomFS folder: file types by extension and signature, sizes, how compressible each kind is.

Reads only; prints counts, sizes, signatures and entropy, never file contents. File names are left out unless
--names is given.

Usage: romfs_report.py <romfs folder> [--json out.json] [--names]
"""
import argparse
import json
import math
import os
import sys
from collections import Counter, defaultdict

SAMPLE = 1 << 16


def entropy(b):
    n = len(b)
    return -sum(c / n * math.log2(c / n) for c in Counter(b).values()) if n else 0.0


def signature(b):
    head = b[:4]
    return head.decode('ascii') if len(head) == 4 and all(0x20 < c < 0x7F for c in head) else head.hex()


def profile(root, names=False):
    kinds = defaultdict(lambda: {'files': 0, 'bytes': 0, 'largest': 0, 'signatures': Counter(), 'e': []})
    top, listing = Counter(), []
    for folder, dirs, files in os.walk(root):
        dirs.sort()
        for fn in sorted(files):
            if fn == '.DS_Store':
                continue
            path = os.path.join(folder, fn)
            size, rel = os.path.getsize(path), os.path.relpath(path, root)
            with open(path, 'rb') as f:
                head = f.read(4)
                f.seek(size // 2 if size > 2 * SAMPLE else 0)
                mid = f.read(SAMPLE)
            k = kinds[os.path.splitext(fn)[1].lower() or '(none)']
            k['files'] += 1
            k['bytes'] += size
            k['largest'] = max(k['largest'], size)
            k['signatures'][signature(head)] += 1
            k['e'].append(entropy(mid))
            top[rel.split(os.sep)[0] if os.sep in rel else '(root)'] += size
            if names:
                listing.append([rel, size])
    out = {'files': sum(k['files'] for k in kinds.values()), 'bytes': sum(k['bytes'] for k in kinds.values()),
           'bytes_by_top_folder' if names else 'top_folders': dict(top.most_common()) if names else len(top), 'types': {}}
    for ext, k in sorted(kinds.items(), key=lambda x: -x[1]['bytes']):
        e = k.pop('e')
        out['types'][ext] = {**k, 'signatures': dict(k['signatures'].most_common(6)), 'entropy_mean': round(sum(e) / len(e), 2)}
    # Frostbite keeps its data in superbundles: .toc (table of contents), .sb (bundles), .cas / .cat (content store)
    out['frostbite_layout_files'] = {x: out['types'][x]['files'] for x in ('.toc', '.sb', '.cas', '.cat') if x in out['types']}
    if names:
        out['listing'] = listing
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('romfs')
    ap.add_argument('--json')
    ap.add_argument('--names', action='store_true')
    a = ap.parse_args()
    if not os.path.isdir(a.romfs):
        sys.exit(f'{a.romfs}: no such folder')
    r = profile(a.romfs, a.names)
    print(f"{r['files']} files, {r['bytes'] / 1e9:.2f} GB; Frostbite-style containers: {r['frostbite_layout_files'] or 'none'}")
    print('| Type | Files | Size (MB) | Largest (MB) | Entropy (bits/byte) | Signatures |\n|---|---|---|---|---|---|')
    for ext, k in r['types'].items():
        print(f"| {ext} | {k['files']} | {k['bytes'] / 1e6:.1f} | {k['largest'] / 1e6:.1f} | {k['entropy_mean']} | {k['signatures']} |")
    if a.json:
        os.makedirs(os.path.dirname(os.path.abspath(a.json)), exist_ok=True)
        with open(a.json, 'w') as f:
            json.dump(r, f, indent=1)


if __name__ == '__main__':
    main()
