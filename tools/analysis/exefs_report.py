"""Static profile of a program's ExeFS: what a recompiler and runtime would have to handle.

Input: a folder with the program's NSO files (main, rtld, sdk, subsdk0..9) and main.npdm, extracted by you from your
own copy. Output: Markdown on stdout, the full data with --json. It holds counts, sizes, hashes, SDK / NVN symbol
names and SDK library tags - no code and no game data - so it can be shared or committed.

Modules that the game loads from its RomFS (.nro, .nrs) are included with --romfs.

Usage: exefs_report.py <exefs folder> [--romfs <romfs folder>] [--json out.json] [--lasrecomp reference/LASRecomp]
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import code_scan  # noqa: E402
import npdm  # noqa: E402
from nso_image import R_NAMES, NsoError, open_module  # noqa: E402

SVC_NOTES = {0x4B: 'CreateCodeMemory (JIT)', 0x4C: 'ControlCodeMemory (JIT)', 0x73: 'SetProcessMemoryPermission',
             0x77: 'MapProcessCodeMemory', 0x78: 'UnmapProcessCodeMemory'}

# (name, mask, value) in order: the first match counts. Anything the Switch's Cortex-A57 (ARMv8.0-A) can't run points at
# another target CPU, or at data inside the text segment.
FEATURES = [
    ('svc', 0xFFE0001F, 0xD4000001), ('brk', 0xFFE0001F, 0xD4200000),
    ('exclusive pair (LDXP/STXP)', 0xBFA00000, 0x88200000),
    ('exclusive (LDXR/STXR)', 0x3FA00000, 0x08000000),
    ('acquire/release (LDAR/STLR)', 0x3FA00000, 0x08800000),
    ('v8.1 CAS', 0x3FA07C00, 0x08A07C00), ('v8.1 atomic (LDADD/SWP..)', 0x3F200C00, 0x38200000),
    ('barrier', 0xFFFFF01F, 0xD503301F), ('crc32', 0x7FE0E000, 0x1AC04000),
    ('aes', 0xFF3E0C00, 0x4E280800), ('sha', 0xFF208C00, 0x5E000000), ('sha2', 0xFF3E0C00, 0x5E280800),
    ('v8.2 dot product', 0x9F20FC00, 0x0E009400), ('v8.2 half-precision scalar', 0xFF200000 | 0xC00000, 0x1EE00000),
    ('v8.3 pointer auth branch', 0xFEFFF800, 0xD61F0800),
    ('mrs/msr', 0xFFD00000, 0xD5100000), ('blr', 0xFFFFFC1F, 0xD63F0000), ('br', 0xFFFFFC1F, 0xD61F0000),
    ('ret', 0xFFFFFC1F, 0xD65F0000), ('bl', 0xFC000000, 0x94000000),
]

# (code for another CPU than the Switch's, or data: these are looked at one by one)
FOREIGN = ('v8.1 CAS', 'v8.1 atomic (LDADD/SWP..)', 'v8.2 dot product', 'v8.2 half-precision scalar', 'v8.3 pointer auth branch')

IMPORT_GROUPS = [
    ('NVN', r'^nvn'), ('dynamic modules (nn::ro)', r'nn2ro'), ('JIT (nn::jit)', r'nn3jit'),
    ('graphics (nn::gfx/vi/g3d)', r'nn\d(gfx|vi|g3d|ui2d|font)'), ('sockets/network', r'nn\d(socket|nifm|ssl|web|npns)|curl'),
    ('accounts/online', r'nn\d(account|friends|nex|ec|aoc)'), ('audio', r'nn\d(audio|codec|atk|audioctrl)|[Oo]pus'),
    ('video', r'nn\d+(mmnv|movie|mmcv)|[Mm]ovie|OMX'), ('input', r'nn3hid'), ('filesystem', r'nn2fs'), ('os/threads', r'nn2os|pthread'),
    ('applet', r'nn\d(oe|applet|la|swkbd|err)'), ('C++ exceptions', r'__cxa_(throw|rethrow|begin_catch|end_catch)|_Unwind_|__gxx_personality'),
    ('setjmp/longjmp', r'(set|long)jmp'),
]

# Evidence only: how often a marker occurs in read-only data and where first. A hit is a lead, never proof on its own.
MARKERS = {
    'Frostbite': rb'[Ff]rostbite', 'Frostbite fb:: / 2fb': rb'\bfb::|N2fb', 'EASTL': rb'EASTL|eastl', 'EA core (EA::)': rb'\bEA::|N2EA',
    'DirtySDK / ProtoSSL': rb'DirtySDK|[Pp]roto(SSL|Http)|DirtyCast', 'Blaze (EA online)': rb'\bBlaze\b|N5Blaze',
    'Denuvo': rb'[Dd]enuvo', 'Unreal': rb'UnrealEngine|/Script/Engine', 'Unity / il2cpp': rb'UnityEngine|il2cpp',
    'Havok': rb'[Hh]avok|hkp[A-Z]', 'Wwise': rb'Wwise|AK::', 'FMOD': rb'FMOD', 'Lua': rb'Lua 5\.\d|luaL_', 'Scaleform': rb'Scaleform',
    'Oodle': rb'[Oo]odle', 'zstd': rb'[Zz]std|ZSTD', 'LZ4': rb'LZ4', 'Opus': rb'libopus|opus_', 'VP9/VP8': rb'libvpx|VP9', 'glslc / GLASM': rb'glslc|GLASM',
}


def lasrecomp_info(root):
    """What the reference project implements, read from its source."""
    info = {'nvn': {}, 'svcs': set(), 'services': set(), 'lifter': None}
    if not root or not os.path.isdir(os.path.join(root, 'runtime')):
        return info
    for folder, _d, files in os.walk(os.path.join(root, 'runtime')):
        for fn in files:
            if not fn.endswith(('.c', '.h', '.cpp')):
                continue
            with open(os.path.join(folder, fn), encoding='utf-8', errors='replace') as f:
                s = f.read()
            # (PLAIN: a macro around NVN for commands that are only recorded)
            for m in re.finditer(r'^(?:NVN|PLAIN)\((nvn\w+)[^)]*\)\s*(\{\s*\(void\)\s*c;\s*\})?', s, re.M):
                info['nvn'][m.group(1)] = 'no-op' if m.group(2) else 'implemented'
            for m in re.finditer(r'SERVICE\("([^"]+)"', s):
                info['services'].add(m.group(1))
            if fn == 'kernel.c':
                body = s[s.index('static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc) {'):]
                for line in re.findall(r'^    (case 0x.*)$', body, re.M):
                    info['svcs'] |= {int(x, 16) for x in re.findall(r'case 0x([0-9A-Fa-f]+):', line)}
    sys.dont_write_bytecode = True  # (nothing is written into the reference tree)
    sys.path.insert(0, os.path.join(root, 'tools'))
    try:
        import lifter
        info['lifter'] = (lifter.Lifter(0x7000000000, 'c'), lifter.Unsupported)
    except ImportError as e:
        print(f'note: LASRecomp lifter not loaded ({e})', file=sys.stderr)
    return info


def instruction_profile(n, ref):
    words, lo = n.words(), n.segments['text'][0]
    fdes = n.fde_ranges()
    covered = Counter()
    for a, b in fdes:
        covered.update(words[(a - lo) // 4:(b - lo) // 4])
    described = sum(covered.values())
    # Too few frame descriptions (code built without unwind tables): the whole segment, data between functions included
    partial = described < 0.9 * len(words)
    base = Counter(words) if partial else covered
    del covered
    feats, svcs, foreign = Counter(), Counter(), {}
    for w, k in base.items():
        for name, mask, val in FEATURES:
            if w & mask == val:
                feats[name] += k
                if name == 'svc':
                    svcs[w >> 5 & 0xFFFF] += k
                elif name in FOREIGN:
                    foreign[w] = name
                break
    out = {'words': len(words), 'words_in_described_functions': described, 'functions_described': len(fdes),
           'counted_over': 'whole text' if partial else 'described functions',
           'unique_words': len(base), 'features': dict(feats), 'svcs': {f'{k:#04x}': v for k, v in sorted(svcs.items())}}
    junk = {w for w in base if w >> 16 == 0}
    if ref['lifter']:
        lift, unsupported = ref['lifter']
        bad, reasons = 0, Counter()
        for w, k in base.items():
            try:
                kind = lift.lift(w, 0x7000000000).kind
            except unsupported as e:
                bad += k
                reasons[re.sub(r'\b[0-9a-f]{8}\b', 'XXXXXXXX', str(e))] += k
                if w not in foreign:
                    junk.add(w)
                continue
            if kind == 'trap' and w & 0xFFE0001F != 0xD4200000:
                bad += k
                reasons['not an instruction (padding or data)'] += k
                junk.add(w)
        out['lasrecomp_unsupported'] = {'words': bad, 'reasons': dict(reasons.most_common(20))}
    if foreign:
        sure = code_scan.in_code(words, [i for i, w in enumerate(words) if w in foreign], junk)
        out['foreign_cpu_instructions_among_code'] = dict(Counter(foreign[words[i]] for i in sure))
        out['foreign_cpu_offsets'] = [f'{lo + i * 4:#x}' for i in sure[:20]]
    pairs = list(code_scan.address_pairs(words, lo))
    calls, pointed, taken, outside = code_scan.function_starts(words, lo, n.pointers(), pairs)
    every = calls | pointed | taken
    out['starts'] = {k: {'found': len(v), 'after_a_function_end': code_scan.after_terminator(words, lo, v)}
                     for k, v in (('called', calls), ('pointer_in_data', pointed - calls), ('address_in_code', taken - calls - pointed))}
    out['starts']['total'] = len(every)
    out['calls_leaving_the_text'] = outside
    known = {a for a, _b in fdes} | {x[3] for x in getattr(n, 'static_syms', []) if x[1] & 15 == 2 and x[2] and lo <= x[3]}
    if known:
        out['starts']['described_functions_found'] = round(len(known & every) / len(known), 4)
    out['indirect_branches'] = code_scan.indirect_branches(words)
    names, used = code_scan.nvn_use(n, words, lo, every)
    if names:
        out['nvn_function_pointers'], out['nvn_used'] = len(names), used
    return out


def profile(path, n, ref):
    ro_off, ro_size = n.segments['rodata']
    ro = bytes(n.image[ro_off:ro_off + ro_size])
    lo, size = n.segments['text']
    starts = {a for a, _b in n.fde_ranges()} | {s[3] for s in n.exports() if s[1] & 15 == 2}
    pointers = {p for p in n.pointers() if lo <= p < lo + size and not p & 3}
    markers = {}
    for name, rx in MARKERS.items():
        hits = [m.start() for m in re.finditer(rx, ro)]
        if hits:
            markers[name] = {'hits': len(hits), 'first_offset': f'{ro_off + hits[0]:#x}'}
    imports = [s[0] for s in n.imports()]
    groups = {}
    for name, rx in IMPORT_GROUPS:
        hit = sorted(i for i in imports if re.search(rx, i))
        if hit:
            groups[name] = hit
    rest = sorted(set(imports) - {i for g in groups.values() for i in g})
    if rest:
        groups['other'] = rest
    static = getattr(n, 'static_syms', [])
    return {
        'format': type(n).__name__[:3].upper(), 'build_id': n.build_id, 'file_size': os.path.getsize(path), 'compressed': n.compressed, 'hashes_ok': n.hash_ok,
        'segments': {k: {'offset': f'{v[0]:#x}', 'size': v[1]} for k, v in n.segments.items()}, 'bss': n.bss,
        'image_size': n.size, 'needed': n.needed, 'symbol_hash': getattr(n, 'hash_kind', None),
        'relocations': dict(Counter(R_NAMES.get(r[1], str(r[1])) for r in n.relocs)), 'relr': len(n.relr),
        'imports': len(imports), 'exports': len(n.exports()), 'import_groups': groups,
        'function_starts': {'described_or_exported': len(starts), 'only_seen_as_pointers': len(pointers - starts)},
        'sdk_tags': sorted({m.decode('ascii') for m in re.findall(rb'SDK [A-Z]{2,4}\+[\x21-\x7e]+', ro)}),
        'nvn_names': sorted({m.decode() for m in re.findall(rb'\bnvn[A-Z][A-Za-z0-9]{3,60}(?=\0)', ro)}),
        'markers': markers, 'code': instruction_profile(n, ref),
        'static_symbols': len(static), 'static_function_symbols': sum(1 for x in static if x[1] & 15 == 2 and x[2]),
    }


def rom_modules(folder):
    """Modules in the RomFS, and what the .nrr (the list of permitted ones) says about them."""
    found, lists = [], []
    for top, dirs, files in os.walk(folder):
        dirs.sort()
        for fn in sorted(files):
            path = os.path.join(top, fn)
            if fn.lower().endswith(('.nro', '.nrs', '.nso', '.nss')) and not fn.startswith('._'):
                found.append(path)
            elif fn.lower().endswith('.nrr') and not fn.startswith('._'):
                lists.append(path)
    return found, lists


def read_nrr(path):
    with open(path, 'rb') as f:
        b = f.read()
    if b[:4] != b'NRR0':
        raise NsoError('not an NRR0 file')
    program, _size, _kind, at, count = struct.unpack_from('<QIIII', b, 0x330)
    return {'program_id': f'{program:016X}', 'hashes': [b[at + i * 32:at + i * 32 + 32].hex() for i in range(count)]}


def build(folder, ref, romfs=None):
    out = {'modules': {}, 'errors': {}}
    images = {}
    paths = [os.path.join(folder, fn) for fn in sorted(os.listdir(folder))]
    extra, lists = rom_modules(romfs) if romfs else ([], [])
    for path in [p for p in paths if os.path.isfile(p)] + extra:
        fn = os.path.basename(path)
        with open(path, 'rb') as f:
            raw = f.read()
        try:
            if raw[:4] == b'META':
                out['npdm'] = npdm.parse(raw)
                continue
            n = open_module(raw)
            if n:
                print(f'reading {fn} ...', file=sys.stderr, flush=True)
                images[fn], out['modules'][fn] = n, profile(path, n, ref)
                if path in extra:
                    out['modules'][fn]['sha256'] = hashlib.sha256(raw).hexdigest()
        except (NsoError, ValueError, struct.error, IndexError) as e:
            out['errors'][fn] = str(e)
    for path in lists:
        fn = os.path.basename(path)
        try:
            r = read_nrr(path)
        except (NsoError, struct.error) as e:
            out['errors'][fn] = str(e)
            continue
        listed = [k for k, m in out['modules'].items() if m.get('sha256') in r['hashes']]
        out.setdefault('module_lists', {})[fn] = {'program_id': r['program_id'], 'entries': len(r['hashes']), 'found': listed}
    provided = {s[0] for n in images.values() for s in n.exports()}
    out['unresolved_imports'] = sorted({s[0] for n in images.values() for s in n.imports()
                                        if s[0] not in provided and s[1] >> 4 != 2})
    # The pointers that code really loads, where the modules show them; else every NVN name in their data, which is too many
    shown = any('nvn_used' in m['code'] for m in out['modules'].values())
    wanted = set()
    for m in out['modules'].values():
        wanted |= set(m['code'].get('nvn_used', []) if shown else m['nvn_names'])
    if ref['nvn']:
        out['nvn_against_lasrecomp'] = {
            'wanted_by_game': len(wanted), 'implemented': len([x for x in wanted if ref['nvn'].get(x) == 'implemented']),
            'no_op_in_lasrecomp': sorted(x for x in wanted if ref['nvn'].get(x) == 'no-op'),
            'missing_in_lasrecomp': sorted(x for x in wanted if x not in ref['nvn'] and x != 'nvnBootstrapLoader')}
    used = {int(k, 16) for m in out['modules'].values() for k in m['code']['svcs']}
    if ref['svcs']:
        out['svcs_not_in_lasrecomp'] = [f'{s:#04x} {SVC_NOTES.get(s, "")}'.strip() for s in sorted(used - ref['svcs'])]
    if 'npdm' in out and ref['services']:
        out['services_not_in_lasrecomp'] = [s for s in out['npdm']['services'] if '(host)' not in s and s not in ref['services']]
    return out


def markdown(r):
    L = ['# ExeFS profile', '']
    if 'npdm' in r:
        L += [f"- {k}: {', '.join(map(str, v)) if isinstance(v, list) else v}" for k, v in r['npdm'].items()] + ['']
    L += ['| Module | Text | RO | Data + BSS | Functions (FDE) | Imports | Exports | RELR | Hashes |', '|---|---|---|---|---|---|---|---|---|']
    mb = lambda v: f'{v / 1e6:.2f} MB'
    for k, m in r['modules'].items():
        s = m['segments']
        ok = 'ok' if m['hashes_ok'] and all(m['hashes_ok'].values()) else 'BAD' if m['hashes_ok'] else 'none'
        L.append(f"| {k} | {mb(s['text']['size'])} | {mb(s['rodata']['size'])} | {mb(s['data']['size'] + m['bss'])} | "
                 f"{m['code']['functions_described']} | {m['imports']} | {m['exports']} | {m['relr']} | {ok} |")
    for k, m in r['modules'].items():
        c = m['code']
        L += ['', f'## {k}', '', f"- build ID `{m['build_id'][:40]}`, needs {m['needed'] or 'nothing'}, symbol hash: {m['symbol_hash']}",
              f"- relocations: {m['relocations']}, RELR {m['relr']}",
              f"- code words: {c['words']:,}, in described functions: {c['words_in_described_functions']:,}",
              f"- function starts: {c['starts']}", f"- indirect branches: {c['indirect_branches']}",
              f"- instruction features ({c['counted_over']}): {c['features']}", f"- supervisor calls: {c['svcs']}"]
        if 'foreign_cpu_offsets' in c:
            L.append(f"- instructions of a newer CPU among code: {c['foreign_cpu_instructions_among_code'] or 'none'}")
        if 'nvn_used' in c:
            L.append(f"- NVN function pointers: {c['nvn_function_pointers']}, loaded by code: {len(c['nvn_used'])}")
        if m['static_symbols']:
            L.append(f"- static symbols: {m['static_symbols']}, of functions: {m['static_function_symbols']}")
        if 'lasrecomp_unsupported' in c:
            u = c['lasrecomp_unsupported']
            L.append(f"- LASRecomp's lifter refuses {u['words']} words: {u['reasons']}")
        L.append('- import groups: ' + ', '.join(f'{g} {len(v)}' for g, v in m['import_groups'].items()))
        if m['markers']:
            L.append('- markers (leads, not proof): ' + ', '.join(f"{g} x{v['hits']}" for g, v in m['markers'].items()))
        L += [f'- {t}' for t in m['sdk_tags']]
    L += ['', '## Gaps', '', f"- unresolved strong imports: {len(r['unresolved_imports'])} {r['unresolved_imports'][:40]}"]
    for k in ('svcs_not_in_lasrecomp', 'services_not_in_lasrecomp', 'nvn_against_lasrecomp'):
        if k in r:
            L.append(f'- {k}: {r[k]}')
    for k, v in r.get('module_lists', {}).items():
        L.append(f"- {k}: program {v['program_id']}, {v['entries']} permitted module(s), present: {v['found'] or 'none'}")
    L += [f'- could not read {k}: {v}' for k, v in r['errors'].items()]
    return '\n'.join(L) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('exefs')
    ap.add_argument('--romfs')
    ap.add_argument('--json')
    ap.add_argument('--lasrecomp', default=os.path.join(HERE, '..', '..', 'reference', 'LASRecomp'))
    a = ap.parse_args()
    if not os.path.isdir(a.exefs):
        sys.exit(f'{a.exefs}: no such folder')
    if a.romfs and not os.path.isdir(a.romfs):
        sys.exit(f'{a.romfs}: no such folder')
    r = build(a.exefs, lasrecomp_info(a.lasrecomp), a.romfs)
    if not r['modules']:
        sys.exit(f"no readable module in {a.exefs} {r['errors'] or ''}")
    if a.json:
        os.makedirs(os.path.dirname(os.path.abspath(a.json)), exist_ok=True)
        with open(a.json, 'w') as f:
            json.dump(r, f, indent=1)
    sys.stdout.write(markdown(r))


if __name__ == '__main__':
    main()
