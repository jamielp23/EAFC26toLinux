"""Shader instructions that runtime/graphics/maxwell_extra.inc translates: a compute shader made here from machine words is translated, compiled,
validated and run by Vulkan (a processor-only driver such as lavapipe is enough); what it writes is compared with what the console would give.

Needs clang, the Vulkan headers and loader, glslangValidator and spirv-val. Usage: run_shaders.py [--build folder]
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'support'))
import runtime_build  # noqa: E402

RZ, ALWAYS = 255, 7 << 16
TEXTURE = lambda i, whole=False: i | whole << 19  # noqa: E731  (the numbers that the runtime puts into the constant buffer)
SAMPLER = lambda i: i << 20  # noqa: E731
D2, D2_ARRAY = 1 << 1, 1 << 1 | 1            # TEX's dimension with its array bit
I_BUFFER, I_2D, I_2D_ARRAY = 1, 3, 4        # an image's
bits = lambda f: struct.unpack('<I', struct.pack('<f', f))[0]  # noqa: E731


class Shader:
    def __init__(self):
        self.words, self.want, self.names = [], [], []
        self.numbers = []  # c2: what names textures, samplers, images

    def op(self, top, *fields):
        w = top << 48 | ALWAYS
        for at, v in fields:
            w |= v << at
        self.words.append(w)

    def let(self, r, v):  # MOV32I
        self.op(0x0100, (0, r), (12, 15), (20, v & 0xFFFFFFFF))

    def number(self, r, v):  # MOV r, c2[]
        if v not in self.numbers:
            self.numbers.append(v)
        self.op(0x4C98, (0, r), (39, 15), (20, self.numbers.index(v)), (34, 2))

    def pair(self, r, texture, sampler):  # as FC 26 does it: LOP.OR of two constants
        self.number(r, texture)
        if sampler not in self.numbers:
            self.numbers.append(sampler)
        self.op(0x4C40, (0, r), (8, r), (41, 1), (20, self.numbers.index(sampler)), (34, 2), (48, 7))

    def out(self, name, r, *want):  # SUST.P of registers from r on, one component each
        for k, v in enumerate(want):
            self.let(40, len(self.want))
            self.op(0xEB20, (0, r + k), (8, 40), (20, 1), (33, I_2D), (39, 42))
            self.want.append(v)
            self.names.append(f'{name}[{k}]')

    def tex(self, d, coordinates, more, dimension, mask=15, level=0, offset=0, compare=0):
        self.op(0xDEB8, (0, d), (8, coordinates), (20, more), (28, dimension), (31, mask), (36, offset), (37, level), (50, compare))

    def gather(self, d, coordinates, more, dimension, part=0, offsets=0, compare=0):
        self.op(0xDEF8, (0, d), (8, coordinates), (20, more), (28, dimension), (31, 15), (36, offsets), (38, part), (50, compare))

    def code(self):
        words, out = self.words + [0xE30000000007000F, 0xE2400FFFFF87000F], []
        for i in range(0, len(words), 3):
            out += [0, *words[i:i + 3]]
        return struct.pack(f'<{len(out)}Q', *out)


def program():
    s = Shader()
    texel = lambda x, y, z=0, level=0: [bits(k * 1000 + z * 200 + level * 100 + y * 10 + x) for k in range(4)]  # noqa: E731  (shader_host.cpp)
    s.let(41, 0)
    s.number(42, TEXTURE(10, True))

    s.let(0, bits(2.5 / 8)), s.let(1, bits(5.5 / 8)), s.pair(4, TEXTURE(0), SAMPLER(0)), s.let(5, bits(0.0))
    s.tex(8, 0, 4, D2, level=3)
    s.out('TEX.B.LL', 8, *texel(2, 5))
    s.tex(8, 0, 4, D2, mask=0b1010, level=3)
    s.out('TEX.B with a mask', 8, texel(2, 5)[1], texel(2, 5)[3])
    s.tex(8, 0, 4, D2)
    s.out('TEX.B without a level, in a compute shader', 8, *texel(2, 5))
    s.let(0, bits(1.5 / 4)), s.let(1, bits(2.5 / 4)), s.let(5, bits(1.0)), s.let(6, 0xF1)  # +1, -1 texels
    s.tex(8, 0, 4, D2, level=3, offset=1)
    s.out('TEX.B.LL.AOFFI', 8, *texel(2, 1, level=1))
    s.let(5, 0xF1)
    s.tex(8, 0, 4, D2, level=1, offset=1)  # level 0: 8 texels wide
    s.out('TEX.B.LZ.AOFFI', 8, *texel(4, 4))
    s.let(16, 2), s.let(17, bits(1.5 / 4)), s.let(18, bits(3.5 / 4)), s.pair(4, TEXTURE(1), SAMPLER(0))
    s.tex(8, 16, 4, D2_ARRAY, level=1)
    s.out('TEX.B array', 8, *texel(1, 3, 2))
    s.pair(4, TEXTURE(2), SAMPLER(1)), s.let(0, bits(1.5 / 4)), s.let(1, bits(2.5 / 4))  # depth 9/16
    for ref, want in ((8.5, 1.0), (9.5, 0.0)):
        s.let(5, bits(ref / 16))
        s.tex(8, 0, 4, D2, mask=1, level=1, compare=1)
        s.out(f'TEX.B.DC {ref}', 8, bits(want))

    # Gathering between texels (1, 1) and (2, 2): the order is lower left, lower right, upper right, upper left
    s.let(0, bits(0.5)), s.let(1, bits(0.5))
    around = lambda f, x=1, y=1: [f(x, y + 1), f(x + 1, y + 1), f(x + 1, y), f(x, y)]  # noqa: E731
    s.pair(4, TEXTURE(0), SAMPLER(0))
    s.gather(8, 0, 4, D2, part=1)
    s.out('TLD4.B', 8, *around(lambda x, y: texel(x, y)[1], 3, 3))
    s.let(5, 0x013F)  # x - 1, y + 1
    s.gather(8, 0, 4, D2, part=2, offsets=1)
    s.out('TLD4.B.AOFFI', 8, *around(lambda x, y: texel(x, y)[2], 2, 4))
    s.let(5, 0x00010000), s.let(6, 0x3F3F0200)  # (0, 0) (1, 0) (0, 2) (-1, -1)
    s.gather(8, 0, 4, D2, part=0, offsets=2)
    s.out('TLD4.B.PTP', 8, *(texel(3 + x, 3 + y)[0] for x, y in ((0, 0), (1, 0), (0, 2), (-1, -1))))
    s.pair(4, TEXTURE(2), SAMPLER(1)), s.let(5, bits(8.5 / 16))
    s.gather(8, 0, 4, D2, compare=1)
    s.out('TLD4.B.DC', 8, *around(lambda x, y: bits(1.0 if 8.5 <= y * 4 + x else 0.0)))
    s.pair(4, TEXTURE(3, True), SAMPLER(0))
    s.gather(8, 0, 4, D2)
    s.out('TLD4.B of whole numbers', 8, *around(lambda x, y: 0x80000000 + y * 10 + x))

    # One texel by whole numbers: the texture named by its place in c2, and by a register
    def fetch(d, at, texture, dimension, mask=15, level=None):
        if texture not in s.numbers:
            s.numbers.append(texture)
        if level is not None:
            s.let(5, level)
        s.op(0xDC38, (0, d), (8, at), (20, 255 if level is None else 5), (28, dimension), (31, mask), (36, s.numbers.index(texture)), (55, level is not None))
    s.let(0, 3), s.let(1, 6)
    fetch(8, 0, TEXTURE(0), D2)
    s.out('TLD', 8, *texel(3, 6))
    fetch(8, 0, TEXTURE(0), D2, mask=0b101)
    s.out('TLD with a mask', 8, texel(3, 6)[0], texel(3, 6)[2])
    s.let(1, 2)
    fetch(8, 0, TEXTURE(0), D2, level=1)
    s.out('TLD.LL', 8, *texel(3, 2, level=1))
    fetch(8, 0, TEXTURE(3, True), D2)
    s.out('TLD of whole numbers', 8, 0x80000000 + 23)
    s.let(16, 2), s.let(17, 1), s.let(18, 3)
    fetch(8, 16, TEXTURE(1), D2_ARRAY)
    s.out('TLD array', 8, *texel(1, 3, 2))
    s.number(4, TEXTURE(0)), s.let(5, 1)
    s.op(0xDD38, (0, 8), (8, 0), (20, 4), (28, D2), (31, 15), (55, 1))
    s.out('TLD.B.LL', 8, *texel(3, 2, level=1))

    # The steps of the place from pixel to pixel given: x's and y's to the right, then x's and y's downwards... in turn for each of x and y
    s.let(1, bits(1.5 / 4)), s.let(2, bits(2.5 / 4)), s.pair(0, TEXTURE(0), SAMPLER(0))
    for step, level, x, y in ((1 / 8, 0, 3, 5), (2 / 8, 1, 1, 2)):  # one texel of the greater level to a pixel, or two
        s.let(4, bits(step)), s.let(5, 0), s.let(6, 0), s.let(7, bits(step))
        s.op(0xDE78, (0, 8), (8, 0), (20, 4), (28, D2), (31, 15))
        s.out(f'TXD.B, level {level}', 8, *texel(x, y, level=level))
    s.let(4, 0), s.let(5, bits(2 / 8)), s.let(6, 0), s.let(7, 0)  # (downwards alone)
    s.op(0xDE78, (0, 4), (8, 0), (20, 4), (28, D2), (31, 15))  # (into the registers that it reads)
    s.out('TXD.B downwards', 4, *texel(1, 2, level=1))
    s.let(4, bits(2 / 8)), s.let(5, 0), s.let(6, 0), s.let(7, 0)
    s.op(0xDE38, (0, 8), (8, 1), (20, 4), (28, D2), (31, 0b110), (36, s.numbers.index(TEXTURE(0))))
    s.out('TXD', 8, *texel(1, 2, level=1)[1:3])

    # Images
    load = lambda d, at, h, dim, *f: s.op(0xEB00, (0, d), (8, at), (33, dim), (39, h), *f)  # noqa: E731
    store = lambda d, at, h, dim, *f: s.op(0xEB20, (0, d), (8, at), (33, dim), (39, h), *f)  # noqa: E731
    s.let(0, 2), s.let(1, 3), s.number(4, TEXTURE(5))
    load(8, 0, 4, I_2D, (20, 15))
    s.out('SULD.P', 8, bits(2 * 51 / 255), bits(3 * 51 / 255), bits(1.0), bits(0.0))
    load(8, 0, 4, I_2D, (20, 4), (52, 1))
    s.out('SULD.B', 8, 102 | 153 << 8 | 255 << 16)
    for k, f in enumerate((1.0, 0.2, 0.0, 0.6)):
        s.let(12 + k, bits(f))
    store(12, 0, 4, I_2D, (20, 15))
    load(8, 0, 4, I_2D, (20, 4), (52, 1))
    s.out('SUST.P', 8, 255 | 51 << 8 | 153 << 24)
    s.let(12, 0x01020304)
    store(12, 0, 4, I_2D, (20, 4), (52, 1))
    load(8, 0, 4, I_2D, (20, 4), (52, 1))
    s.out('SUST.B', 8, 0x01020304)
    s.number(4, TEXTURE(6, True))
    load(8, 0, 4, I_2D, (20, 1))
    s.out('SULD.P of whole numbers', 8, 0xFF32)
    load(8, 0, 4, I_2D, (20, 3), (52, 1))
    s.out('SULD.B.S16', 8, 0xFFFFFF32)
    s.let(0, 20), s.number(4, TEXTURE(7, True)), s.let(12, 1234)
    load(8, 0, 4, I_BUFFER, (20, 1))
    store(12, 0, 4, I_BUFFER, (20, 1))
    load(9, 0, 4, I_BUFFER, (20, 1))
    s.out('an image buffer', 8, 60, 1234)
    s.let(0, 1), s.let(1, 2), s.let(2, 0x70002), s.number(4, TEXTURE(8, True))  # (the layer: the lower half)
    load(8, 0, 4, I_2D_ARRAY, (20, 1))
    s.out('an image array', 8, 0x80000000 + 400 + 21)
    s.number(4, TEXTURE(9)), s.let(12, 0xF0)
    for name, what, want in (('add', 0, 0x80000015), ('max', 2, 0x80000105), ('and', 5, 0x80000105), ('or', 6, 0), ('xor', 7, 0xF0), ('exchange', 8, 0), ('min', 1, 0xF0), ('add', 0, 0xF0), ('exchange', 8, 0x1E0), ('add', 0, 0xF0)):
        s.op(0xEA70, (0, 8), (8, 0), (20, 12), (29, what), (33, I_2D), (39, 4))
        s.out('SUATOM ' + name, 8, want)

    # Shared memory
    memory = lambda top, r, at, size, offset: s.op(top, (0, r), (8, at), (20, offset & 0xFFFFFF), (48, size))  # noqa: E731
    s.let(0, 0x100), s.let(12, 0x81828384), s.let(13, 0x11223344), s.let(14, 0x55), s.let(15, 0x99AABBCC)
    memory(0xEF58, 12, 0, 6, 0x10)
    memory(0xEF48, 8, 0, 6, 0x10)
    s.out('STS.128, LDS.128', 8, 0x81828384, 0x11223344, 0x55, 0x99AABBCC)
    for name, size, offset, want in (('U8', 0, 0x11, 0x83), ('S8', 1, 0x11, 0xFFFFFF83), ('U16', 2, 0x12, 0x8182), ('S16', 3, 0x12, 0xFFFF8182), ('32', 4, 0x1C, 0x99AABBCC)):
        memory(0xEF48, 8, 0, size, offset)
        s.out('LDS.' + name, 8, want)
    s.let(0, 0x120)
    memory(0xEF58, 14, 0, 0, -0xE), memory(0xEF58, 15, 0, 2, -0xC), memory(0xEF48, 8, 0, 5, -0x10)
    s.out('STS.U8, STS.U16, LDS.64', 8, 0x81558384, 0x1122BBCC)
    # ATOMS at the same place: it gives back what was there
    s.let(9, 0x11C)
    for name, what, value, before in (('exchange', 8, 0x5A, 0x99AABBCC), ('add', 0, 7, 0x5A), ('max', 2, 0x100, 0x61), ('and', 5, 0x0F0, 0x100)):
        s.let(13, value)
        s.op(0xEC00, (0, 8), (8, 9), (20, 13), (28, 0), (30, 0), (52, what))
        s.out('ATOMS ' + name, 8, before)
    # Multiplications in which 0 wins, and the same without the mark
    for name, top, bit, more, want in (('FMUL', 0x5C68, 45, [(20, 14)], (0, 0)), ('FMUL32I', 0x1E00, 54, [(20, bits(1.5))], (0, bits(1.5) | 0x80000000)), ('FFMA', 0x5980, 54, [(20, 14), (39, 15)], (bits(0.25), bits(0.25)))):
        s.let(13, 0), s.let(14, 0x7F800000), s.let(15, bits(0.25))
        s.op(top, (0, 8), (8, 13), *more, (bit, 1))
        s.let(13, 0x7FC00000 if name != 'FMUL32I' else bits(-1.0))
        if name != 'FMUL32I':
            s.let(14, 0)
        s.op(top, (0, 9), (8, 13), *more, (bit, 1))
        s.out(f'{name}.DNZ', 8, *want)
    s.let(13, bits(3.0)), s.let(14, bits(-2.0)), s.let(15, bits(0.25))
    s.op(0x5980, (0, 8), (8, 13), (20, 14), (39, 15), (54, 1)), s.op(0x5C68, (0, 9), (8, 13), (20, 14), (41, 6), (45, 1))
    s.out('DNZ without a 0', 8, bits(-5.75), bits(-12.0))
    # VMNMX of whole registers: the least, the greatest, and a sum with the third
    s.let(13, 7), s.let(14, 0xFFFFFFF0), s.let(15, 5)
    for name, more, then, signed, want in (('least', 0, 5, 0, 5), ('greatest', 1, 6, 0, 0xFFFFFFF0), ('least with signs', 0, 5, 1, 0xFFFFFFF0), ('clamped', 1, 5, 1, 5), ('sum', 0, 4, 0, 12)):
        s.op(0x3A00, (0, 8), (8, 13), (20, 14), (28, 6), (36, 6), (39, 15), (48, signed), (49, signed), (50, 1), (51, then), (54, signed), (56, more))
        s.out('VMNMX ' + name, 8, want)
    # LEA with a register, a constant and a number, and the one that the game uses in two shaders (its own registers and numbers, 0x36D7040002D7394A)
    s.op(0x5BD7, (0, 8), (8, 15), (20, 13), (39, 4)), s.out('LEA', 8, 5 * 16 + 7)
    s.op(0x5BD7, (0, 8), (8, 15), (20, 13), (39, 4), (45, 1)), s.out('LEA negated', 8, (7 - 5 * 16) & 0xFFFFFFFF)
    s.number(9, 0x3000), s.op(0x4BD7, (0, 8), (8, 15), (20, s.numbers.index(0x3000)), (34, 2), (39, 1)), s.out('LEA with a constant', 8, 0x300A)
    s.op(0x36D7, (0, 8), (8, 15), (20, 0x2D), (39, 8)), s.out('LEA with a number', 8, 5 * 256 + 0x2D)
    s.op(0x37D7, (0, 8), (8, 15), (20, 0x7FFFF), (39, 8)), s.out('LEA with a negative number', 8, 5 * 256 - 1)
    # LEA.HI: (r14:r13 << 5 >> 32) + r15, and with r14:r13 negated; BFE of a reversed word
    s.let(13, 0xF8000001), s.let(14, 0x23), s.let(15, 0x1000)
    s.op(0x5BDF, (0, 8), (8, 13), (20, 15), (28, 5), (39, 14))
    s.out('LEA.HI', 8, 0x1000 + (((0x23F8000001 << 5) >> 32) & 0xFFFFFFFF))
    s.op(0x5BDF, (0, 8), (8, 13), (20, 15), (28, 5), (37, 1), (39, 14))
    s.out('LEA.HI negated', 8, (0x1000 + ((-0x23F8000001 & 0xFFFFFFFFFFFFFFFF) >> 27)) & 0xFFFFFFFF)
    s.number(9, 0x2000)  # (in c2, whose place the next one names)
    s.op(0x1800, (0, 8), (8, 13), (20, s.numbers.index(0x2000)), (34, 2), (39, 14), (48, 7), (51, 5))
    s.out('LEA.HI with a constant', 8, 0x2000 + (((0x23F8000001 << 5) >> 32) & 0xFFFFFFFF))
    s.op(0x1800, (0, 8), (8, 13), (20, s.numbers.index(0x2000)), (34, 2), (39, 14), (48, 7), (51, 5), (56, 1))
    s.out('LEA.HI with a constant, negated', 8, (0x2000 + ((-0x23F8000001 & 0xFFFFFFFFFFFFFFFF) >> 27)) & 0xFFFFFFFF)
    s.let(15, 4 | 8 << 8)
    s.op(0x5C00, (0, 8), (8, 13), (20, 15), (40, 1))
    s.out('BFE.BREV', 8, int(f'{0xF8000001:032b}'[::-1], 2) >> 4 & 0xFF)

    return s


def branches():
    """Loops and conditions as the game's shaders have them: a loop left by a break and one left by its own condition, with sums that depend on both sides
    of a condition. The translator has to give nested code: as one big switch in a loop, real drivers take seconds over a long shader."""
    s = Shader()
    here = lambda: len(s.words)  # noqa: E731
    place = lambda i: (i + i // 3 + 1) * 8  # (a word of timing before every three)  # noqa: E731

    def jump(top, predicate=7, inverted=0, to=None):  # returns what sets the target, if that comes later
        i = here()
        s.words.append(0)

        def aim(target):
            s.words[i] = top << 48 | (predicate | inverted << 3) << 16 | ((place(target) - place(i) - 8) & 0xFFFFFF) << 20 | (0xF if top in (0xE240,) else 0)
        return aim(to) if to is not None else (lambda: aim(here()))
    ends = lambda top, predicate, inverted=0: s.words.append(top << 48 | (predicate | inverted << 3) << 16 | 0xF)  # SYNC, BRK  # noqa: E731
    compare = lambda p, a, b, how: s.op(0x5B60, (3, p), (0, 7), (8, a), (20, b), (39, 7), (49, how))  # ISETP: 1 less, 2 equal  # noqa: E731
    add = lambda d, a, b: s.op(0x5C10, (0, d), (8, a), (20, b))  # noqa: E731
    s.let(41, 0), s.number(42, TEXTURE(10, True))
    # for (i = 0;; i++) { if (i == 10) break; if (i & 1) odd += i; else even += i * 2; }
    s.let(0, 0), s.let(1, 0), s.let(2, 0), s.let(3, 1), s.let(4, 10)
    after = jump(0xE2A0)  # PBK
    top = here()
    compare(0, 0, 4, 2)
    ends(0xE340, 0)  # BRK
    s.op(0x5C40, (0, 5), (8, 0), (20, 3))  # LOP.AND
    compare(1, 5, 3, 2)
    joined = jump(0xE290)  # SSY
    odd = jump(0xE240, 1)
    add(2, 2, 0), add(2, 2, 0)
    ends(0xF0F8, 7)
    odd()
    add(1, 1, 0)
    ends(0xF0F8, 7)
    joined()
    add(0, 0, 3)
    jump(0xE240, to=top)
    after()
    s.out('a loop with a break', 0, 10, 25, 40)
    # do { n += 3; if (n < 12) few++; } while (n < 20)
    s.let(6, 0), s.let(7, 0), s.let(8, 3), s.let(9, 12), s.let(10, 20)
    top = here()
    add(6, 6, 8)
    compare(0, 6, 9, 1)
    past = jump(0xE240, 0, 1)
    add(7, 7, 3)
    past()
    compare(1, 6, 10, 1)
    jump(0xE240, 1, to=top)
    s.out('a loop with its condition at the end', 6, 21, 3)
    return s


def table():
    """A switch over a jump table that lies in the constants (c1), as compilers make it: LDC, BRX, and cases that each go to the end. Two of them in a row."""
    s = Shader()
    s.constants = []
    place = lambda i: (i + i // 3 + 1) * 8  # noqa: E731
    s.let(41, 0), s.number(42, TEXTURE(10, True))
    for value in (2, 0):
        start = len(s.constants)
        s.let(0, value * 4), s.let(8, 1)
        s.op(0xEF94, (0, 1), (8, 0), (20, start * 4 + 16), (36, 1))  # LDC r1, c1[r0 + ...]
        brx = len(s.words)
        s.words.append(0xE250 << 48 | 7 << 16 | 1 << 8 | 0xF)
        ends, targets = [], []
        for case in range(4):
            targets.append(place(len(s.words)) - place(brx) - 8)
            s.let(8, 100 + case)
            ends.append(len(s.words)), s.words.append(0)
        for i in ends:
            s.words[i] = 0xE240 << 48 | 7 << 16 | 0xF | ((place(len(s.words)) - place(i) - 8) & 0xFFFFFF) << 20
        s.constants += targets
        s.out('a switch', 8, 100 + value)
    s.constants = [0] * 4 + s.constants
    return s


def votes():
    """VOTE among four invocations, of which only the first says yes. Each writes the same results."""
    s = Shader()
    s.let(41, 0)
    s.number(42, TEXTURE(10, True))
    s.op(0xF0C8, (0, 0), (20, 0x21))  # S2R: the place in the group
    s.op(0x5B60, (3, 1), (0, 7), (8, 0), (20, RZ), (39, 7), (49, 2))  # ISETP.EQ p1
    for name, what, predicate, inverted, ballot, want in (('any', 1, 1, 0, 1, 1), ('all', 0, 1, 0, 1, 0), ('equal', 2, 1, 0, 1, 0), ('any', 1, 7, 1, 0, 0), ('all', 0, 7, 0, 15, 1),
                                                         ('equal', 2, 7, 1, 0, 1), ('all', 0, 1, 1, 14, 0)):
        s.op(0x50D8, (0, 8), (39, predicate), (42, inverted), (45, 2), (48, what))
        s.let(9, 0), s.let(10, 1)
        s.op(0x5CA0, (0, 9), (8, 10), (20, RZ), (39, 2))  # SEL
        s.out(f'VOTE.{name}', 8, ballot, want)
    return s


def small_array(at):
    """A fragment shader that declares 256 bytes of local memory and reads and writes them at calculated places: the array must come out bigger (see
    tests/support/runtime_build.py). Returns what is wrong."""
    s = Shader()
    s.let(0, 4), s.let(1, 7)
    s.op(0xEF54, (0, 1), (8, 0), (20, 8)), s.op(0xEF44, (0, 2), (8, 0), (20, 4))  # STL, LDL
    with open(at('array.words'), 'wb') as f:
        f.write(bytes(0x34) + struct.pack('<I', 0x100) + bytes(0x48) + s.code())
    subprocess.run([at('shader_host'), 'translate', at('array.words'), at('array.frag')], check=True)
    subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.3', at('array.frag'), '-o', at('array.spv')], check=True, stdout=subprocess.DEVNULL)
    with open(at('array.frag')) as f:
        text = f.read()
    return [] if 'uint lmem[128];' in text and 'lmem[(' in text else ['a small local array']


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--build')
    a = ap.parse_args()
    build = os.path.abspath(a.build or tempfile.mkdtemp())
    os.makedirs(build, exist_ok=True)
    at = lambda f: os.path.join(build, f)  # noqa: E731
    headers = os.path.join(runtime_build.LAS, 'nvn', 'maxwell')
    source = runtime_build.corrected('nvn/maxwell/translate.c', build)
    subprocess.run(['clang', '-std=gnu11', '-D_GNU_SOURCE', '-O1', '-g', '-w', '-D_FORTIFY_SOURCE=2', '-I', headers, '-c', source, '-o', at('translate.o')], check=True)
    subprocess.run(['clang++', '-std=c++20', '-O1', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-I', headers, os.path.join(HERE, 'shader_host.cpp'), os.path.join(runtime_build.ROOT, 'runtime', 'graphics', 'trace.cpp'), '-I', os.path.join(runtime_build.ROOT, 'runtime', 'graphics'),
                    at('translate.o'), '-lvulkan', '-o', at('shader_host')], check=True)
    bad = []
    for name, s, group in (('one', program(), 1), ('branches', branches(), 1), ('table', table(), 1), ('votes', votes(), 4)):
        with open(at(name + '.words'), 'wb') as f:
            f.write(s.code())
        c1 = struct.pack(f'<{len(s.constants)}i', *s.constants) if hasattr(s, 'constants') else b''
        with open(at(name + '.c1'), 'wb') as f:
            f.write(c1)
        with open(at(name + '.constants'), 'wb') as f:
            f.write(struct.pack('<64I', *s.numbers, *[0] * (64 - len(s.numbers))) + bytes(256) + c1.ljust(256, b'\0'))
        subprocess.run([at('shader_host'), 'translate', at(name + '.words'), at(name + '.comp'), *([at(name + '.c1')] if c1 else [])], check=True)
        with open(at(name + '.comp')) as f:
            if 'switch (pc)' in f.read():
                bad.append('a state machine')
                print(f'FAILED: {name}: branches as one big switch')
        subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.3', at(name + '.comp'), '-o', at(name + '.spv')], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', at(name + '.spv')], check=True)
        r = subprocess.run([at('shader_host'), 'run', at(name + '.spv'), at(name + '.constants'), str(group)], capture_output=True, text=True)
        if r.returncode:
            sys.exit(f'FAILED: the shader did not run ({r.returncode}): {r.stderr[-1500:]}')
        device, *got = r.stdout.splitlines()
        wrong = [f'{n}: {int(g, 16):#x}, not {w:#x}' for n, g, w in zip(s.names, got, s.want)
                 if abs(int(g, 16) - w) > n.startswith('SULD.P[')]  # (from 8 bits to a float: the last bit is the driver's)
        print('\n'.join('FAILED: ' + b for b in wrong) or f'ok: {len(s.want)} results of {len(s.words)} shader instructions, on {device}')
        bad += wrong
    wrong = small_array(at)
    for name in ('one.comp', 'branches.comp', 'table.comp', 'votes.comp', 'array.frag'):  # as the runtime follows them step by step
        new = at('traced-' + name)
        subprocess.run([at('shader_host'), 'trace', at(name), new], check=True)
        r = subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.3', new, '-o', new + '.spv'], capture_output=True, text=True)
        if r.returncode or subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', new + '.spv']).returncode:
            wrong.append('following ' + name + ': ' + r.stdout[:600])
    print('\n'.join('FAILED: ' + b for b in wrong) or 'ok: a small local array is made bigger; five shaders with every step written down')
    sys.exit(bool(bad + wrong))


if __name__ == '__main__':
    main()
