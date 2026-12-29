"""Checks of the generator's own parts: python3 -m unittest discover -s tests/recompiler (no game files, no compiler)."""
import os
import struct
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(ROOT, 'recompiler'))
import jump_tables  # noqa: E402

LO, TABLE, NOP, RET = 0x7000000000, 0x7000100000, 0xD503201F, 0xD65F03C0


def adr(rd, pc, to, page=False):
    d = (to >> 12) - (pc >> 12) if page else to - pc
    return 0x10000000 | page << 31 | (d & 3) << 29 | (d >> 2 & 0x7FFFF) << 5 | rd


def b(pc, to, cond=None):
    return 0x14000000 | (to - pc) // 4 & 0x3FFFFFF if cond is None else 0x54000000 | ((to - pc) // 4 & 0x7FFFF) << 5 | cond


class JumpTables(unittest.TestCase):
    """A switch on w0 as compilers write it: ldrh w8, [x9, w0, uxtw #1]; adr x10, base; add x8, x10, w8, sxth #2; br x8."""

    def switch(self, size, br, cases, before=(), after=()):
        """The code (size words) with a switch whose br is at word `br`. `before`: words that end where the switch begins."""
        w = [NOP] * size
        at = br - 5
        pc = lambda i: LO + i * 4
        w[at - len(before):at] = before
        w[at:br + 1] = [adr(9, pc(at), TABLE, True), 0x91000129, 0x78605928, adr(10, pc(at + 3), pc(br + 1)), 0x8B28A948, 0xD61F0100]
        table = struct.pack(f'<{len(cases) + len(after)}h', *(c - br - 1 for c in cases), *after)
        read = lambda a, n: table[a - TABLE:a - TABLE + n] if TABLE <= a <= TABLE + len(table) - n else None
        return jump_tables.Code(w, LO, read), w

    def resolve(self, code, br):
        return jump_tables.resolve(code, LO + br * 4, LO, code.hi)

    def test_check_gives_the_exact_count(self):
        code, _w = self.switch(64, 20, [30, 40, 50], [0x7100081F, b(LO + 14 * 4, LO + 60 * 4, 8)], [3, 4])  # cmp w0, #2; b.hi
        t = self.resolve(code, 20)
        self.assertEqual((t.targets, t.exact), ([LO + c * 4 for c in (30, 40, 50)], True))

    def test_without_a_check_reads_to_the_first_impossible_entry(self):
        code, _w = self.switch(64, 20, [30, 40, 50], after=[3, 1000, 4])
        t = self.resolve(code, 20)
        self.assertEqual((t.targets, t.exact), ([LO + c * 4 for c in (24, 30, 40, 50)], False))

    def test_check_that_does_not_lead_to_the_switch(self):
        # cmp w0, #0; b.hi; b away: the switch itself is entered from somewhere else
        code, _w = self.switch(64, 20, [30, 40, 50], [0x7100001F, b(LO + 13 * 4, LO + 60 * 4, 8), b(LO + 14 * 4, LO + 61 * 4)], [1000])
        self.assertEqual(self.resolve(code, 20).targets, [LO + c * 4 for c in (30, 40, 50)])

    def test_case_far_before_the_switch(self):
        code, _w = self.switch(20000, 15000, [15100, 100, 15200], after=[-15002])
        self.assertEqual(self.resolve(code, 15000).targets, [LO + c * 4 for c in (100, 15100, 15200)])

    def test_table_address_kept_on_the_stack(self):
        code, w = self.switch(64, 40, [50, 60])
        w[2:5] = [adr(3, LO + 8, TABLE, True), 0x91000063, 0xF90037E3]  # str x3, [sp, #0x68]
        w[35:37] = [NOP, 0xF94037E9]                                      # ldr x9, [sp, #0x68]
        self.assertEqual(self.resolve(code, 40).targets, [LO + 50 * 4, LO + 60 * 4])
        w[10] = 0xF90037E4  # something else is stored there too
        t = self.resolve(code, 40)
        self.assertEqual((t.targets, t.base), (None, LO + 41 * 4))

    def test_returns_without_ret(self):
        BR30, MOV, BR4, CALL = 0xD61F03C0, 0xAA1E03E4, 0xD61F0080, 0x94000010  # br x30; mov x4, x30; br x4; bl
        for w, expected in (([NOP, BR30], True), ([MOV, CALL, BR4], True), ([CALL, BR30], False), ([CALL, MOV, BR4], False),
                            ([CALL, 0xA8C17BFD, BR30], True),     # ldp x29, x30, [sp], #0x10
                            ([CALL, 0xF84107FE, BR30], True),     # ldr x30, [sp], #0x10
                            ([0xF940001E, BR30], False),          # ldr x30, [x0]
                            ([0xAA0003FE, BR30], False), ([NOP, BR4], False)):  # mov x30, x0
            code = jump_tables.Code(w, LO, lambda a, n: None)
            self.assertEqual(jump_tables.is_return(code, LO + (len(w) - 1) * 4, LO), expected, [hex(x) for x in w])

    def test_what_a_call_changes(self):
        for w in (0x94000010, 0xD63F00A0):  # bl; blr x5
            self.assertEqual([r for r in range(31) if jump_tables.writes(w, r)], [0, 1, 30])

    def test_which_registers_change(self):
        for w, r in ((0x4EB28FDE, []),              # mul v30.4s, v30.4s, v18.4s
                     (0x0E043C1E, [30]),            # umov w30, v0.s[0]
                     (0x1E220C23, []), (0x9E660003, [3]), (0x1E380003, [3]), (0x1E220003, []),  # fcsel; fmov x3, d0; fcvtzs; scvtf
                     (0x7A4D1B85, []),              # ccmp w28, #13, #5, ne
                     (0x4CDF7000, [0]), (0x4C407000, []),  # ld1 {v0.16b}, [x0], #16; the same without the write-back
                     (0xA8C17BFD, [29, 30]), (0xF9400001, [1]), (0xF9000001, []), (0xC8027C01, [1, 2, 31])):
            self.assertEqual([x for x in range(32) if jump_tables.writes(w, x)] if w != 0xA8C17BFD else
                             [x for x in range(31) if jump_tables.writes(w, x)], r, hex(w))

    def test_target_calculated_without_a_table(self):
        w = [adr(9, LO, LO + 16), 0x927E0400, 0x8B000129, 0xD61F0120, NOP, RET]  # adr x9; and x0, x0, #0xc; add x9, x9, x0; br x9
        t = jump_tables.resolve(jump_tables.Code(w, LO, lambda a, n: None), LO + 12, LO, LO + 24)
        self.assertEqual((t.targets, t.base), (None, LO + 16))

    def test_other_indirect_branches(self):
        w = [0xF9400008, 0xD61F0100, RET, NOP]  # ldr x8, [x0]; br x8
        self.assertIsNone(jump_tables.resolve(jump_tables.Code(w, LO, lambda a, n: None), LO + 4, LO, LO + 16))


if __name__ == '__main__':
    unittest.main()
