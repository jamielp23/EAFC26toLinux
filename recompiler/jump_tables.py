"""Finds the targets of `br xN` from the code that computes xN, for the forms that clang and GCC write:

    ldrb / ldrh / ldr w  entry, [table, index]      add  xN, base, entry [, sxtb / sxth / sxtw / lsl] #2      br xN
    ldrsw                entry, [table, index]      add  xN, table, entry                                     br xN

(A table of 64-bit pointers needs none of this: each entry is a relocated word, so each target is a function start already.)

Every entry of a real table leads into the code. So reading up to the first one that does not gives a set that holds all real
targets, perhaps with some extra. With the bounds check found as well, it is exact.
"""
import struct
from typing import NamedTuple

LIMIT = 8192  # entries
WINDOW = 96   # instructions before the br in which its pieces are looked for
FAR = 4096    # the same for the table's address, which may be made once for a whole function


class Table(NamedTuple):
    targets: list   # sorted; None if the br does use a table, but the table was not found
    exact: bool     # the bounds check was found
    base: int       # what the entries are added to
    at: int         # where the table is
    end: int        # the first byte after the entries that were read


def sext(v, bits):
    return v - (1 << bits) if v >> (bits - 1) & 1 else v


def writes(w, r):
    """Whether this instruction may write general register r."""
    if w >> 26 == 0x25 or w & 0xFFFFFC1F == 0xD63F0000:
        # A call may change x0 to x18. But code that goes on to read one, other than for the result, knows that this callee
        # keeps it: so do the calls that find thread-local variables.
        return r < 2 or r == 30
    top = w >> 25 & 15
    if top & 5 == 4:  # loads and stores: a loaded register, or the base that is written back
        vector = w >> 26 & 1
        pair = w >> 27 & 7 == 5
        back = (w >> 23 & 1 if pair else w & 0x3B200400 == 0x38000400) and w >> 5 & 31 == r
        if w & 0x3F000000 == 0x08000000:  # exclusive: also the status register
            return r in (w & 31, w >> 10 & 31, w >> 16 & 31)
        if w & 0xBE000000 == 0x0C000000:  # ld1 to st4: only the base, if it is written back
            return bool(w >> 23 & 1 and w >> 5 & 31 == r)
        load = w >> 22 & 1 if pair else w >> 22 & 3 or w & 0x3B000000 == 0x18000000
        return bool(back or load and not vector and (w & 31 == r or pair and w >> 10 & 31 == r))
    if top & 14 == 10:  # branches and system: only mrs writes
        return w & 0xFFF00000 == 0xD5300000 and w & 31 == r
    if top & 7 == 7:  # floating point and vectors: only these write a general register
        to_int = w & 0x5F20FC00 == 0x1E200000 and w >> 16 & 7 not in (2, 3, 7) or w & 0x5F3E0000 == 0x1E180000  # fcvt*, fmov
        return bool(to_int or w & 0xBFE0EC00 == 0x0E002C00) and w & 31 == r  # smov, umov
    return w & 31 == r and w & 0x3FE00000 != 0x3A400000  # (ccmp, ccmn: these bits are flags)


class Code:
    """What the search needs to know of a module: `words` from address `lo`, and data by address."""

    def __init__(self, words, lo, read):
        self.words, self.lo, self.hi, self.read = words, lo, lo + len(words) * 4, read

    def word(self, a):
        return self.words[(a - self.lo) // 4]

    def definition(self, r, before, stop):
        a = before - 4
        while a >= stop:
            if writes(self.word(a), r):
                return a
            a -= 4
        return None

    def constant(self, r, before, stop, end):
        """The address register r holds at `before`, if ADR, or ADRP and ADD, made it in this function (stop..end)."""
        extra = 0
        for _ in range(6):
            a = self.definition(r, before, stop)
            if a is None:
                return None
            w = self.word(a)
            if w & 0x1F000000 == 0x10000000:
                imm = sext((w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3, 21)
                return ((a & ~0xFFF) + (imm << 12) if w >> 31 else a + imm) + extra
            if w & 0xFF800000 == 0x91000000:
                extra += (w >> 10 & 0xFFF) << (12 if w >> 22 & 1 else 0)
                r, before = w >> 5 & 31, a
            elif w & 0xFFE0FFE0 == 0xAA0003E0:
                r, before = w >> 16 & 31, a
            elif w & 0xFFC003E0 == 0xF94003E0:  # kept on the stack: whatever the function stores there, if that is one constant
                stores = [b for b in range(stop, end, 4) if self.word(b) & 0xFFFFFFE0 == w & 0xFFBFFFE0]
                kept = {self.constant(self.word(b) & 31, b, stop, 0) for b in stores} if end else set()
                v = kept.pop() if len(kept) == 1 else None
                return None if v is None else v + extra
            else:
                return None
        return None

    def bound(self, r, load, stop):
        """How many values the index can have, from `cmp index, #n` and the branch after it, or from a mask."""
        same, a = {r}, load - 4  # registers that hold the index at this point
        while a >= stop and same:
            w = self.word(a)
            if w >> 26 == 5 or w & 0xFF9FFC1F == 0xD61F0000:  # b, br, ret: what is before it does not lead here
                return None
            if w & 0x7F80001F == 0x7100001F and w >> 5 & 31 in same and not w >> 22 & 1:
                n = w >> 10 & 0xFFF
                for b in range(a + 4, min(a + 36, load), 4):
                    x = self.word(b)
                    if x & 0xFF000010 == 0x54000000:
                        return {8: n + 1, 9: n + 1, 2: n, 3: n}.get(x & 15)
                return None
            hit = [x for x in same if writes(w, x)]
            if hit:
                src = None
                if w & 0x7FE0FFE0 == 0x2A0003E0:  # mov
                    src = w >> 16 & 31
                elif w & 0x7F800000 in (0x53000000, 0x13000000) and w >> 16 & 63 == 0:  # uxtb, uxth, uxtw, sxt*
                    src = w >> 5 & 31
                elif w & 0x7FFF0000 == 0x12000000 or w & 0xFFFF0000 == 0x92400000:  # and with a mask of low bits
                    return (2 << (w >> 10 & 63)) if w >> 10 & 63 < 13 else None
                same -= set(hit)
                if src is not None and src != 31:
                    same.add(src)
            else:  # another register that gets a copy of the index: a check on it counts too
                if w & 0x7FE0FFE0 == 0x2A0003E0 and w >> 16 & 31 in same and self.definition(w & 31, load, a + 4) is None:
                    same.add(w & 31)
            a -= 4
        return None


def is_return(code, br, entry):
    """Whether the br at `br` returns to the caller, as hand-written assembly does it: br x30, or br xN after mov xN, x30, while
    x30 is as the caller left it, or was loaded back from the stack."""
    r, at = code.word(br) >> 5 & 31, br
    if r != 30:
        at = code.definition(r, br, entry)
        if at is None or code.word(at) & 0xFFFFFFE0 != 0xAA1E03E0:
            return False
    made = code.definition(30, at, entry)
    if made is None:
        return True
    w = code.word(made)
    pair, single = w & 0x7E400000 == 0x28400000 and w >> 30 == 2, w & 0xFFC00000 in (0xF9400000, 0xF8400000)
    return (pair or single) and w >> 5 & 31 == 31


def index_load(w):
    """(kind, table register, index register) of a register-offset load that can read a table, or None."""
    if w & 0x3F200C00 != 0x38200800:
        return None
    size, opc, scaled = w >> 30, w >> 22 & 3, w >> 12 & 1
    if size and not scaled:
        return None
    kind = {(0, 1): ('B', 1), (1, 1): ('H', 2), (2, 1): ('I', 4), (2, 2): ('i', 4), (1, 2): ('h', 2), (0, 2): ('b', 1)}.get((size, opc))
    return kind and (*kind, w >> 5 & 31, w >> 16 & 31)


def resolve(code, br, entry, end, trust_check=True):
    """The Table for the br at address `br`, or None if it does not use one. `entry` and `end`: a range sure to hold the
    function. Targets outside it are included only if the bounds check was found (and is to be trusted)."""
    far = max(entry, br - FAR * 4)
    stop = max(entry, br - WINDOW * 4)
    at = code.definition(code.word(br) >> 5 & 31, br, stop)
    if at is None or code.word(at) & 0xFFE00000 not in (0x8B000000, 0x8B200000):  # add, shifted or extended register
        return None
    w = code.word(at)
    rn, rm, extended = w >> 5 & 31, w >> 16 & 31, w >> 21 & 1
    shift = w >> 10 & (7 if extended else 63)
    narrow = {4: 'b', 5: 'h', 6: 'i', 0: 'B', 1: 'H', 2: 'I'}.get(w >> 13 & 7) if extended else None
    for entry_reg, base_reg in ((rm, rn), (rn, rm)):
        where = code.definition(entry_reg, at, stop)
        load = where is not None and index_load(code.word(where))
        if load and (entry_reg == rm or not shift):
            break
    else:  # calculated in another way: say at least from where, because that address is not a function
        for r in (rn, rm):
            base = code.constant(r, at, far, end)
            if base is not None and entry <= base < end:
                return Table(None, False, base, 0, 0)
        return None
    fmt, size, table, index = load
    base, table_at = code.constant(base_reg, at, far, end), code.constant(table, where, far, end)
    if base is None or shift > 3:
        return None
    if table_at is None:
        return Table(None, False, base, 0, 0)
    count = code.bound(index, where, max(entry, where - WINDOW * 4))
    exact = trust_check and count is not None and 0 < count <= LIMIT
    targets, i = set(), 0
    while i < (count if exact else LIMIT):
        raw = code.read(table_at + i * size, size)
        if raw is None:
            v = None
        else:
            v = struct.unpack('<' + fmt, raw)[0]
            if narrow:
                k = struct.calcsize(narrow)
                v = struct.unpack('<' + narrow, (v & (1 << k * 8) - 1).to_bytes(k, 'little'))[0]
            v = base + (v << shift)
        if v is None or v & 3 or not code.lo <= v < code.hi or not exact and not entry <= v < end:
            if exact:  # (the check belongs to something else)
                return resolve(code, br, entry, end, False)
            break
        targets.add(v)
        i += 1
    return Table(sorted(targets) or None, exact, base, table_at, table_at + i * size)
