import json
import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'game'))
import slow_shaders  # noqa: E402

TEXT = '''uint64_t x_at(uint64_t a, uint n) {
  for (;;) {}
}
void main() {
  uint r0 = 0u;
  uint lmem[128]; for (int li_ = 0; li_ < 128; li_++) lmem[li_] = 0u;
  if (r0 == 1u) { uint la = r0; lmem[((la >> 2) + 1u) & 127u] = 2u; }
  { uint la = r0; uint v = lmem[(la >> 2) & 127u]; }
  r0 = texture(sampler2D(xt1[nonuniformEXT(r0)], xs[nonuniformEXT(r0)]), p);
}
'''


class SlowShaders(unittest.TestCase):
    def test_which_are_slow(self):
        lines = ['[vulkan] 4.0 s for building pipelines: a.vert b1.frag', '[vulkan] 19.4 s for building pipelines: a.vert c2.frag', '[vulkan] 5.0 s for building pipelines: d.vert b1.frag',
                 '[vulkan] 1.1 s for building pipelines: a.vert e3.frag', '[vulkan] 9.0 s for building pipelines: f.comp', '[vulkan] 166.1 s for building pipelines, 322 times, at most 19.42 s: a.vert g.frag']
        self.assertEqual(slow_shaders.slow_ones(lines), ['c2.frag', 'b1.frag'])

    def test_a_start_that_ended_early(self):
        with tempfile.TemporaryDirectory() as d:
            for lines in (['[vulkan] 4.0 s for building pipelines: a.vert b1.frag'], []):  # (no texts: remembered, and still so after the next one)
                self.assertEqual(slow_shaders.summary(lines, d), [])
                with open(os.path.join(d, 'slow-shaders.json')) as f:
                    self.assertEqual(json.load(f), {'waiting': [*slow_shaders.SEEN, 'b1.frag']})

    def test_one_thing_changed(self):
        small, search, same = [slow_shaders.CHANGES[c][0](TEXT) for c in list(slow_shaders.CHANGES)[1:4]]
        self.assertIn('uint lmem[64]; for (int li_ = 0; li_ < 64;', small)
        self.assertIn('lmem[((la >> 2) + 1u) & 63u]', small)
        self.assertIn('lmem[(la >> 2) & 63u]', small)
        self.assertNotIn('127u', small)
        self.assertIn('x_at(uint64_t a, uint n) { return a + uint64_t(yn.x); }\nvoid main', search)
        self.assertNotIn('nonuniform', same)

    def test_counts(self):
        self.assertIn('1 registers, 1 conditions, 0 loops, 0 switches, 1 texture reads, 0 reads by address, 3 uses of an array of 128 words'.replace('3 uses', '2 uses'), slow_shaders.counts(TEXT))


if __name__ == '__main__':
    unittest.main()
