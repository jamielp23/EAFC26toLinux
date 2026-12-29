import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', 'game'))
import pictures  # noqa: E402


class Smaller(unittest.TestCase):
    def test_mean_of_squares(self):
        w, h = 1923, 9  # five by five; three columns and four rows are left over
        data = bytearray(w * h * 3)
        data[(2 * w + 7) * 3 + 1] = 250  # one green place, in the second square of the first row
        data[(6 * w + 0) * 3 + 2] = 100  # (a row that is left over)
        rows = pictures.smaller(w, h, bytes(data))
        self.assertEqual((len(rows), len(rows[0])), (1, w // 5 * 3))
        self.assertEqual(rows[0][:9], bytes([0, 0, 0, 0, 10, 0, 0, 0, 0]))
        self.assertEqual(sum(rows[0]), 10)

    def test_small_ones_stay(self):
        self.assertEqual(pictures.smaller(2, 2, bytes(range(12))), [bytes(range(6)), bytes(range(6, 12))])


if __name__ == '__main__':
    unittest.main()
