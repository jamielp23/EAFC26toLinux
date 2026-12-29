"""tests/game/names.py: the texts that a translated function uses."""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'game'))
import names  # noqa: E402

BASE = 0x7000000000
CODE = '''void f_7000000100(Cpu *c) {
    c->x[0] = (uint64_t)(0x7000001000ull);
    c->x[0] = (uint64_t)(c->x[0] + 0x10ull);
    c->x[1] = (uint64_t)(0x7000001000ull);
    c->x[1] = (uint64_t)(LD64(c->x[1]));
    c->x[1] = (uint64_t)(c->x[1] + 0x20ull);
}
void f_7000000200(Cpu *c) {
    c->x[2] = (uint64_t)(0x7000001020ull);
}
'''


class Names(unittest.TestCase):
    def test_busy(self):
        image = bytearray(0x1100)
        image[0x1010:0x101F] = b'WaitForPlayer\0\0'
        image[0x1020:0x102A] = b'other one\0'
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, 'main_0000.c'), 'w') as f:
                f.write(CODE)
            log = ['[busy] thread 80: 12 main+0x100', '[busy] thread 81: 3 main+0x100', '[busy] thread 80: 9 sdk+0x200', '[busy] thread 80: 9 main+0x200 (nnMain+0x0)']
            self.assertEqual(names.busy(log, d, {'main': (BASE, bytes(image))}), ['[names] main+0x100, thread 80,81: WaitForPlayer'])

    def test_text(self):
        image = b'\0abc\0Some text\0a\x01bcd\0x1y2\0' + b'Z' * 500
        self.assertIsNone(names.text_at(image, 1))           # too short
        self.assertEqual(names.text_at(image, 5), 'Some text')
        self.assertIsNone(names.text_at(image, 7))           # the middle of one
        self.assertIsNone(names.text_at(image, 15))          # not only letters
        self.assertIsNone(names.text_at(image, -5))


if __name__ == '__main__':
    unittest.main()
