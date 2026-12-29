"""What can be told about code without frame descriptions: function starts, indirect branches, suspicious instructions.

AArch64 instructions are all four bytes, so a text segment can be read word by word from start to end; only data
placed between functions is misread, and that is why finds are checked against their neighbours.
"""
from collections import Counter

TERMINATORS = ('ret', 'b', 'br', 'brk', 'nop', 'udf / zero')


def sext(v, bits):
    return v - (1 << bits) if v >> (bits - 1) else v


def terminator(w):
    """How the word before a function start ends the previous one, or None."""
    if w & 0xFFFFFC1F == 0xD65F0000: return 'ret'
    if w >> 26 == 0x05: return 'b'
    if w & 0xFFFFFC1F == 0xD61F0000: return 'br'
    if w & 0xFFE0001F == 0xD4200000: return 'brk'
    if w == 0xD503201F: return 'nop'
    if w >> 16 == 0: return 'udf / zero'
    return None


def address_pairs(words, lo):
    """(index, register, address, is_load) of each ADRP completed by an ADD or a 64-bit LDR within 8 words."""
    n = len(words)
    for i in [i for i, w in enumerate(words) if w & 0x9F000000 == 0x90000000]:
        w = words[i]
        rd = w & 31
        page = (lo + i * 4 & ~0xFFF) + (sext((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21) << 12)
        for j in range(i + 1, min(i + 9, n)):
            x = words[j]
            if x >> 5 & 31 == rd:
                if x & 0xFFC00000 == 0x91000000:  # add xd, xn, #lo12
                    yield j, x & 31, page + (x >> 10 & 0xFFF), False
                    break
                if x & 0xFFC00000 == 0xF9400000:  # ldr xt, [xn, #lo12]
                    yield j, x & 31, page + (x >> 10 & 0xFFF) * 8, True
                    break
            if x & 0x9F00001F == 0x90000000 | rd:  # the register is reused
                break


def function_starts(words, lo, pointers, pairs):
    """Starts found without frame descriptions, by kind of evidence."""
    hi = lo + len(words) * 4
    calls = set()
    outside = 0
    for i in [i for i, w in enumerate(words) if w >> 26 == 0x25]:
        t = lo + i * 4 + (sext(words[i] & 0x3FFFFFF, 26) << 2)
        if lo <= t < hi:
            calls.add(t)
        else:
            outside += 1
    taken = {a for _i, _r, a, load in pairs if not load and lo <= a < hi and not a & 3}
    return calls, {p for p in pointers if lo <= p < hi and not p & 3}, taken, outside


def after_terminator(words, lo, starts):
    return sum(1 for a in starts if a == lo or terminator(words[(a - lo) // 4 - 1]))


def indirect_branches(words):
    """Each BR sorted by how its target was made: a jump table names its entry size, else a tail call or a stub."""
    kinds = Counter()
    for i in [i for i, w in enumerate(words) if w & 0xFFFFFC1F == 0xD61F0000]:
        rn = words[i] >> 5 & 31
        kind = 'tail call or unknown'
        for j in range(i - 1, max(i - 9, -1), -1):
            x = words[j]
            if x & 31 != rn:
                continue
            if x & 0xFFC00000 == 0xF9400000:  # ldr xn, [..., #imm]
                kind = 'import stub' if rn == 17 and x >> 5 & 31 == 16 else 'tail call through a pointer'
                break
            if x & 0xFFE00C00 == 0xF8600800:
                kind = 'jump table, 64-bit entries'
                break
            if x & 0xFFE00000 in (0x8B000000, 0x8B200000, 0x8B800000):  # add xn, base, index
                src = {x >> 5 & 31, x >> 16 & 31}
                for k in range(j - 1, max(j - 9, -1), -1):
                    y = words[k]
                    if y & 31 in src:
                        size = {0x38600800: 8, 0x78600800: 16, 0xB8A00800: 32, 0x78A00800: 16, 0x38A00800: 8,
                                0xB8600800: 32}.get(y & 0xFFE00C00)
                        if size:
                            kind = f'jump table, {size}-bit entries'
                            break
                break
        kinds[kind] += 1
    return dict(kinds.most_common())


def in_code(words, hits, junk, reach=4):
    """Indexes among `hits` whose neighbours are all instructions: not data that happens to look like one."""
    n = len(words)
    return [i for i in hits if not any(words[j] in junk for j in range(max(0, i - reach), min(n, i + reach + 1)) if j != i)]


def written(w):
    """The general register an instruction may write, or None (a guess that errs towards "it writes")."""
    if w >> 25 & 7 in (4, 6):  # loads and stores
        if w >> 26 & 1 or not w >> 22 & 1:  # of vector registers; stores
            return None
    elif w >> 26 & 7 == 7 or w >> 26 & 7 == 5:  # vector arithmetic, branches
        return None
    return w & 31


def nvn_use(n, words, lo, starts):
    """NVN functions whose pointer the code loads: (all names, used names).

    The C++ NVN header keeps one variable per function, pfncpp_nvnXxx. The start-up code stores into all of them, so only
    the loads tell what is really called. Addresses are followed through registers from one function start to the next."""
    where = {}
    for s in list(getattr(n, 'static_syms', [])) + n.syms:
        k = s[0].find('pfncpp_nvn')
        if k >= 0:
            name = s[0][k + 7:]
            where.setdefault(name[:-1] if s[0].startswith('_ZN') and name.endswith('E') else name, s[3])
    if not where:
        return [], []
    variables = {v: k for k, v in where.items() if v}
    got = {at: n.syms[sym][0] for at, typ, sym, _a in n.relocs if typ in (257, 1025) and 'pfncpp_nvn' in n.syms[sym][0]}
    got = {at: s[s.find('pfncpp_nvn') + 7:-1 if s.startswith('_ZN') else None] for at, s in got.items()}
    for at in n.relr:  # hidden variables are reached through a relative GOT entry, if at all
        if n.u64(at) in variables:
            got[at] = variables[n.u64(at)]
    used, known, starts = set(), {}, set(starts)  # known: register -> address, or the name of the variable it points at
    for i, w in enumerate(words):
        if lo + i * 4 in starts:
            known = {}
        if w & 0x9F000000 == 0x90000000:  # adrp
            known[w & 31] = (lo + i * 4 & ~0xFFF) + (sext((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21) << 12)
            continue
        if not known:
            continue
        rn, rd = w >> 5 & 31, w & 31
        if w & 0xFF800000 == 0x91000000 and isinstance(known.get(rn), int):  # add xd, xn, #imm
            known[rd] = known[rn] + ((w >> 10 & 0xFFF) << (12 if w >> 22 & 1 else 0))
            continue
        if w & 0xFFE0FFE0 == 0xAA0003E0 and w >> 16 & 31 in known:  # mov xd, xm
            known[rd] = known[w >> 16 & 31]
            continue
        if w & 0xFFC00000 == 0xF9400000 and rn in known:  # ldr xt, [xn, #imm]
            base, off = known[rn], (w >> 10 & 0xFFF) * 8
            known.pop(rd, None)
            if isinstance(base, str):
                if not off:
                    used.add(base)
            elif base + off in variables:
                used.add(variables[base + off])
            elif base + off in got:
                known[rd] = got[base + off]
            continue
        if w & 0xFFC00000 == 0xA9400000 and isinstance(known.get(rn), int):  # ldp xt, xu, [xn, #imm]
            at = known[rn] + sext(w >> 15 & 127, 7) * 8
            used |= {variables[x] for x in (at, at + 8) if x in variables}
            known.pop(rd, None), known.pop(w >> 10 & 31, None)
            continue
        if w >> 26 == 0x25 or w & 0xFFFFFC1F == 0xD63F0000:  # a call: only x19 to x29 survive
            known = {r: v for r, v in known.items() if 19 <= r <= 29}
            continue
        known.pop(written(w), None)
    return sorted(where.keys() | set(got.values())), sorted(used)
