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


def nvn_use(n, words, lo, pairs):
    """NVN functions whose pointer the code loads. The C++ NVN header keeps one variable per function,
    pfncpp_nvnXxx: the start-up code stores into all of them, so only the loads tell what is really called."""
    where = {}
    for s in list(getattr(n, 'static_syms', [])) + n.syms:
        k = s[0].find('pfncpp_nvn')
        if k >= 0:
            name = s[0][k + 7:]
            where.setdefault(name[:-1] if s[0].startswith('_ZN') and name.endswith('E') else name, s[3])
    variables = {v: k for k, v in where.items() if v}
    got = {at: n.syms[sym][0] for at, typ, sym, _a in n.relocs if typ in (257, 1025) and 'pfncpp_nvn' in n.syms[sym][0]}
    got = {at: s[s.find('pfncpp_nvn') + 7:-1 if s.startswith('_ZN') else None] for at, s in got.items()}
    for at in n.relr:  # hidden variables are reached through a relative GOT entry, if at all
        if n.u64(at) in variables:
            got[at] = variables[n.u64(at)]
    used = set()
    for i, reg, a, load in pairs:
        if load and a in variables:
            used.add(variables[a])
            continue
        name = got.get(a) if load else variables.get(a)
        if not name:
            continue
        for j in range(i + 1, min(i + 65, len(words))):
            x = words[j]
            if x & 0xFFFFFFE0 == 0xF9400000 | reg << 5:  # ldr xt, [reg]
                used.add(name)
                break
            if x & 0xFFFFFFE0 == 0xF9000000 | reg << 5 or x & 0xFFFFFC1F == 0xD65F0000:  # str xt, [reg]; ret
                break
    return sorted(where.keys() | set(got.values())), sorted(used)
