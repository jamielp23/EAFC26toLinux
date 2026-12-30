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
    # VMNMX of whole registers: the least, the greatest, and a sum with the third
    s.let(13, 7), s.let(14, 0xFFFFFFF0), s.let(15, 5)
    for name, more, then, signed, want in (('least', 0, 5, 0, 5), ('greatest', 1, 6, 0, 0xFFFFFFF0), ('least with signs', 0, 5, 1, 0xFFFFFFF0), ('clamped', 1, 5, 1, 5), ('sum', 0, 4, 0, 12)):
        s.op(0x3A00, (0, 8), (8, 13), (20, 14), (28, 6), (36, 6), (39, 15), (48, signed), (49, signed), (50, 1), (51, then), (54, signed), (56, more))
        s.out('VMNMX ' + name, 8, want)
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
    subprocess.run(['clang++', '-std=c++20', '-O1', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-I', headers, os.path.join(HERE, 'shader_host.cpp'),
                    at('translate.o'), '-lvulkan', '-o', at('shader_host')], check=True)
    bad = []
    for name, s, group in (('one', program(), 1), ('votes', votes(), 4)):
        with open(at(name + '.words'), 'wb') as f:
            f.write(s.code())
        with open(at(name + '.constants'), 'wb') as f:
            f.write(struct.pack('<64I', *s.numbers, *[0] * (64 - len(s.numbers))) + bytes(256))
        subprocess.run([at('shader_host'), 'translate', at(name + '.words'), at(name + '.comp')], check=True)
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
    sys.exit(bool(bad))


if __name__ == '__main__':
    main()
