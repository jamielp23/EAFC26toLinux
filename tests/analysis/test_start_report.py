"""What a start report keeps of a long log (tests/game/start_game.py)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'game'))
import start_game  # noqa: E402


class Shortened(unittest.TestCase):
    def test_between(self):
        first, last = start_game.FIRST, start_game.LAST
        told = ['[time]  80 s: 0 frames; 9.8 s for building pipelines', '[still] thread 80: 12 main+0x100', '[vulkan] 9.8 s for building pipelines: 1.frag']
        lines = ['a'] * first + ['b', told[0], 'b', *told[1:], '[time] shared memory mapped at 0'] + ['c'] * last
        self.assertEqual(start_game.shortened(lines), ['a'] * first + ['... 3 lines left out here ...', *told, '...'] + ['c'] * last)
        self.assertEqual(start_game.shortened(lines[:first + last]), lines[:first + last])


if __name__ == '__main__':
    unittest.main()
