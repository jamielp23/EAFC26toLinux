"""The shaders of guest_drawing.c, put together from machine words as a C header."""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'graphics'))
from run_shaders import D2, I_2D, RZ, Shader  # noqa: E402

VERTEX, FRAGMENT, COMPUTE = 1, 5, 0


def attribute(s, r, at, n=4, store=False):  # AST, ALD
    s.op(0xEFF0 if store else 0xEFD8, (0, r), (8, RZ), (20, at), (39, RZ), (47, n - 1))


def constant(s, r, buffer, at, two=False):  # LDC
    s.op(0xEF95 if two else 0xEF94, (0, r), (8, RZ), (20, at), (36, buffer))


def interpolated(s, r, at, n):
    for i in range(n):
        s.op(0xE040, (0, r + i), (8, RZ), (20, RZ), (28, at + 4 * i))


def vertex():  # position (x times the first number of uniform buffer 0), colour, place in the texture
    s = Shader()
    attribute(s, 0, 0x80), attribute(s, 4, 0x90), attribute(s, 8, 0xA0)
    constant(s, 12, 3, 0)
    s.op(0x5C68, (0, 0), (8, 0), (20, 12))
    attribute(s, 0, 0x70, store=True), attribute(s, 4, 0x80, store=True), attribute(s, 8, 0x90, store=True)
    return s


def plain():
    s = Shader()
    interpolated(s, 0, 0x80, 4)
    return s


def both():  # the colour to the second target as well, halved
    s = plain()
    for i in range(4):
        s.let(9, 0x3F000000)
        s.op(0x5C68, (0, 4 + i), (8, i), (20, 9))
    return s


def separate():  # texture and sampler apart, their numbers put together
    s = Shader()
    interpolated(s, 4, 0x90, 2)
    constant(s, 6, 2, 0x168)
    s.op(0x4C40, (0, 6), (8, 6), (41, 1), (20, 0x568 // 4), (34, 2), (48, 7))  # LOP.OR
    s.tex(0, 4, 6, D2)
    return s


def combined():
    s = Shader()
    interpolated(s, 4, 0x90, 2)
    s.op(0xC038, (0, 0), (8, 4), (20, RZ), (29, 1), (31, 15), (36, 0x20 // 4))
    return s


def broken():  # a result that is not a number, out of a constant that is 0: 1 / c3[0x40] * c3[0x44] + c3[0]
    s = Shader()
    constant(s, 4, 3, 0x40)
    s.op(0x5080, (0, 5), (8, 4), (20, 4))  # MUFU.RCP
    constant(s, 6, 3, 0x44), s.op(0x5C68, (0, 7), (8, 5), (20, 6))  # FMUL
    s.op(0x4C58, (0, 0), (8, 7), (20, 0), (34, 3))  # FADD
    s.let(1, 0), s.let(2, 0x3F000000), s.let(3, 0x3F800000)
    return s


def compute():
    """For each i: second[i] = first[i] + uniform[0]; from 0x60 on i | 0x4000 in two bytes each, from 0x90 on the lowest byte of first[i] with its
    sign, from 0xF0 on 16 bytes as they are; image(i, group) = i / 255, 0, 1, 1. The last invocation of a group also writes where no buffer is.
    All write to the address that the uniform buffer names, which lies in memory but in no bound buffer, and add 3 to the word after it."""
    s = Shader()
    s.op(0xF0C8, (0, 0), (20, 0x21)), s.op(0xF0C8, (0, 1), (20, 0x25))  # S2R: the place in the group, the group
    s.op(0x3848, (0, 2), (8, 1), (20, 3)), s.op(0x5C10, (0, 2), (8, 2), (20, 0))  # i = group * 8 + place
    s.op(0x3848, (0, 3), (8, 2), (20, 2))
    constant(s, 4, 0, 0x310, True), constant(s, 6, 0, 0x320, True), constant(s, 8, 3, 0)
    s.op(0x5C10, (0, 4), (8, 4), (20, 3)), s.op(0x5C10, (0, 6), (8, 6), (20, 3))
    s.op(0xEED4, (0, 9), (8, 4), (45, 1))   # LDG
    s.op(0x5C10, (0, 9), (8, 9), (20, 8))
    s.op(0xEEDC, (0, 9), (8, 6), (45, 1))   # STG
    s.op(0xEED1, (0, 9), (8, 4), (45, 1)), s.op(0xEEDC, (0, 9), (8, 6), (20, 0x90), (45, 1))
    s.let(9, 0x77774000), s.op(0x5C10, (0, 9), (8, 9), (20, 2))
    s.op(0x3848, (0, 13), (8, 2), (20, 1)), constant(s, 14, 0, 0x320, True), s.op(0x5C10, (0, 14), (8, 14), (20, 13))
    s.op(0xEEDA, (0, 9), (8, 14), (20, 0x60), (45, 1))
    constant(s, 14, 0, 0x310, True), s.op(0xEED6, (0, 20), (8, 14), (20, 0xF0), (45, 1))
    constant(s, 14, 0, 0x320, True), s.op(0xEEDE, (0, 20), (8, 14), (20, 0xF0), (45, 1))
    s.let(10, 0), s.let(11, 0x12000), s.let(9, 1)
    s.op(0xEEDC, (0, 9), (8, 10), (45, 1))
    constant(s, 10, 3, 0x10, True), s.let(9, 0x600DF00D), s.op(0xEEDC, (0, 9), (8, 10), (45, 1))
    s.let(9, 3), s.op(0xED01, (0, 9), (8, 10), (20, 9), (28, 4))  # ATOM.ADD, a word further
    s.op(0x5CB8, (0, 12), (20, 2), (8, 2), (10, 2))  # I2F
    s.let(13, 0x3B808081), s.op(0x5C68, (0, 12), (8, 12), (20, 13))
    s.let(13, 0), s.let(14, 0x3F800000), s.let(15, 0x3F800000)
    constant(s, 18, 2, 0x120)
    s.op(0x5C98, (0, 16), (20, 0), (39, 15)), s.op(0x5C98, (0, 17), (20, 1), (39, 15))  # MOV
    s.op(0xEB20, (0, 12), (8, 16), (20, 15), (33, I_2D), (39, 18))
    return s


def broken_compute():  # the same into an image of one texel
    s = Shader()
    constant(s, 4, 3, 0x40), constant(s, 6, 3, 0x44)
    s.op(0x5080, (0, 5), (8, 4), (20, 4)), s.op(0x5C68, (0, 12), (8, 5), (20, 6))
    s.let(13, 0), s.let(14, 0), s.let(15, 0x3F800000), s.let(16, 0), s.let(17, 0)
    constant(s, 18, 2, 0x120)
    s.op(0xEB20, (0, 12), (8, 16), (20, 15), (33, I_2D), (39, 18))
    return s


def blob(kind, s, targets=0):
    """As the console's shader compiler lays it out, as far as the runtime reads it."""
    out = bytearray(0x100 if kind == COMPUTE else 0x80)
    struct.pack_into('<I', out, 0, 0x12345679 if kind == COMPUTE else 0x12345678)
    if kind != COMPUTE:
        struct.pack_into('<I', out, 0x30, kind << 10)
        struct.pack_into('<I', out, 0x78, targets)
    code = bytearray(s.code())
    for i in range(0, len(code), 32):
        struct.pack_into('<Q', code, i, 0x001FC400FE2007F1)  # (timing)
    return bytes(out + code) + bytes(64)


def header():
    all_ = {'vertex': blob(VERTEX, vertex()), 'plain': blob(FRAGMENT, plain(), 0xF), 'both': blob(FRAGMENT, both(), 0xFF), 'separate': blob(FRAGMENT, separate(), 0xF),
            'combined': blob(FRAGMENT, combined(), 0xF), 'broken': blob(FRAGMENT, broken(), 0xF), 'compute': blob(COMPUTE, compute()), 'broken_compute': blob(COMPUTE, broken_compute())}
    return ''.join(f'static const u32 {n}_code[] = {{{", ".join(map(hex, struct.unpack(f"<{len(b) // 4}I", b)))}}};\n' for n, b in all_.items())
