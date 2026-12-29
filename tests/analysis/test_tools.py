"""Tests of the analysis tools on files made here (no game files).

    python3 -m unittest discover -s tests/analysis        needs clang and lld; the lz4 package is optional
"""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.dont_write_bytecode = True
sys.path[:0] = [os.path.join(ROOT, *p) for p in (('tools', 'analysis'), ('tools', 'extraction'), ('tests', 'support'))]
import exefs_report  # noqa: E402
import inventory  # noqa: E402
import npdm  # noqa: E402
import romfs_report  # noqa: E402
from elf2nso import convert  # noqa: E402
from nso_image import NsoError, NsoImage, lz4_block  # noqa: E402

GUEST = r'''
extern int _ZN2nn2ro10LoadModuleEv(void);
__attribute__((used)) static const char tag[] = "SDK MW+Example+Middleware-1_2_3-Release";
__attribute__((used)) static const char names[] = "nvnQueueSubmitCommands\0nvnCommandBufferSetPatchSize\0nvnMadeUpEntryPoint";
static int a(void) { return 1; }
static int b(void) { return 2; }
int (*const table[])(void) = {a, b, a, b, a};
int entry(int i) {
    __asm__ volatile("svc #0x1" ::: "x0"); __asm__ volatile("svc #0x4b" ::: "x0");
    __asm__ volatile(".arch_extension lse\n ldadd x1, x2, [x0]" ::: "x2");
    return table[i]() + _ZN2nn2ro10LoadModuleEv() + tag[i] + names[i];
}
'''


def guest(folder, *flags):
    src, so = os.path.join(folder, 'g.c'), os.path.join(folder, 'g.so')
    with open(src, 'w') as f:
        f.write(GUEST)
    subprocess.run(['clang', '--target=aarch64-linux-gnu', '-mcpu=cortex-a57', '-O1', '-fPIC', '-shared', '-nostdlib',
                    '-fasynchronous-unwind-tables', '-fuse-ld=lld', '-Wl,--eh-frame-hdr', *flags, src, '-o', so], check=True)
    with open(so, 'rb') as f:
        return convert(f.read())


def pfs0(files):
    names, table, data, strings = [], b'', b'', b''
    for name, body in files:
        table += struct.pack('<QQII', len(data), len(body), len(strings), 0)
        strings += name.encode() + b'\0'
        data += body
    return b'PFS0' + struct.pack('<III', len(files), len(strings), 0) + table + strings + data


class Nso(unittest.TestCase):
    def test_relr_and_rela_give_the_same_pointers(self):
        with tempfile.TemporaryDirectory() as d:
            rela = NsoImage(guest(d, '-Wl,--hash-style=sysv'))
            relr = NsoImage(guest(d, '-Wl,--hash-style=gnu,--pack-dyn-relocs=relr'))
        self.assertFalse(rela.relr)
        self.assertEqual(len(relr.relr), 5)
        for n in (rela, relr):
            a, b = n.pointers()[:2]
            self.assertEqual(n.pointers(), [a, b, a, b, a])
            self.assertIn(a, [f[0] for f in n.fde_ranges()])
        self.assertEqual({s[0] for s in rela.syms}, {s[0] for s in relr.syms})  # DT_HASH and DT_GNU_HASH counts

    def test_damage_is_noticed(self):
        with tempfile.TemporaryDirectory() as d:
            raw = bytearray(guest(d))
        self.assertTrue(all(NsoImage(bytes(raw)).hash_ok.values()))
        raw[-1] ^= 1
        self.assertFalse(NsoImage(bytes(raw)).hash_ok['data'])
        with self.assertRaises(NsoError):
            NsoImage(bytes(raw[:-9]))

    def test_lz4_without_the_package(self):
        lit = b'abcdefgh'
        block = bytes([8 << 4 | 15]) + lit + struct.pack('<H', 8) + bytes([13]) + bytes([5 << 4]) + b'12345'
        want = lit + lit * 4 + b'12345'
        saved = {k: sys.modules.get(k) for k in ('lz4', 'lz4.block')}
        try:
            sys.modules['lz4'] = sys.modules['lz4.block'] = None  # import fails
            self.assertEqual(lz4_block(block, len(want)), want)
        finally:
            for k, v in saved.items():
                sys.modules.pop(k, None) if v is None else sys.modules.__setitem__(k, v)
        self.assertEqual(lz4_block(block, len(want)), want)


class Report(unittest.TestCase):
    def test_exefs(self):
        with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as exefs:
            with open(os.path.join(exefs, 'main'), 'wb') as f:
                f.write(guest(d))
            r = exefs_report.build(exefs, exefs_report.lasrecomp_info(os.path.join(ROOT, 'reference', 'LASRecomp')))
        m = r['modules']['main']
        self.assertEqual(m['sdk_tags'], ['SDK MW+Example+Middleware-1_2_3-Release'])
        self.assertEqual(m['code']['svcs'], {'0x01': 1, '0x4b': 1})
        self.assertEqual(r['svcs_not_in_lasrecomp'], ['0x4b CreateCodeMemory (JIT)'])
        self.assertEqual(m['code']['features']['v8.1 atomic (LDADD/SWP..)'], 1)
        self.assertEqual(m['code']['lasrecomp_unsupported']['words'], 1)
        self.assertIn('dynamic modules (nn::ro)', m['import_groups'])
        self.assertEqual(r['unresolved_imports'], ['_ZN2nn2ro10LoadModuleEv'])
        nvn = r['nvn_against_lasrecomp']
        self.assertEqual((nvn['implemented'], nvn['no_op_in_lasrecomp'], nvn['missing_in_lasrecomp']),
                         (1, ['nvnCommandBufferSetPatchSize'], ['nvnMadeUpEntryPoint']))
        self.assertIn('nvnMadeUpEntryPoint', exefs_report.markdown(r))

    def test_lasrecomp_inventory(self):
        i = exefs_report.lasrecomp_info(os.path.join(ROOT, 'reference', 'LASRecomp'))
        self.assertEqual(i['nvn']['nvnCommandBufferDispatchCompute'], 'implemented')  # (through the PLAIN macro)
        self.assertEqual(i['nvn']['nvnCommandBufferBeginTransformFeedback'], 'no-op')
        self.assertTrue({0x01, 0x1C, 0x34, 0x45} <= i['svcs'])
        self.assertIn('fsp-srv', i['services'])

    def test_npdm(self):
        b = bytearray(0x200)
        b[:4], b[0xC], b[0x20:0x24] = b'META', 0x07, b'Test'
        struct.pack_into('<I', b, 0x1C, 0x100000)
        struct.pack_into('<II', b, 0x70, 0x80, 0x100)
        b[0x80:0x84] = b'ACI0'
        struct.pack_into('<Q', b, 0x90, 0x0100000000001234)
        services = b'\x01hid' [:1] + b'hi' + b'\x06fsp-srv' + b'\x80a'
        svc = 0x0F | (1 << 1 | 1 << 3) << 5 | 3 << 29  # supervisor calls 3 * 24 + 1 and + 3
        struct.pack_into('<4I', b, 0xA8, 0x60, len(services), 0x80, 4)
        b[0xE0:0xE0 + len(services)] = services
        struct.pack_into('<I', b, 0x100, svc)
        r = npdm.parse(bytes(b))
        self.assertEqual((r['title_id'], r['address_space'], r['is_64bit']), ('0100000000001234', '39-bit', True))
        self.assertEqual(r['services'], ['a (host)', 'fsp-srv', 'hi'])
        self.assertEqual(r['svcs'], [73, 75])


class Files(unittest.TestCase):
    def test_inventory(self):
        good = os.urandom(0x400)
        name = hashlib.sha256(good).hexdigest()[:32] + '.nca'
        with tempfile.TemporaryDirectory() as d:
            nsp = pfs0([(name, good), ('0' * 32 + '.cnmt.nca', good), ('x.tik', b'ticket')])
            for fn, body in (('ok.nsp', nsp), ('cut.nsp', nsp[:-0x200]), ('bad.nsp', b'PFS0' + b'\xff' * 40)):
                with open(os.path.join(d, fn), 'wb') as f:
                    f.write(body)
            r = {e['name']: e for e in inventory.inventory(d)}
        c = r['ok.nsp']['contents']
        self.assertTrue(r['ok.nsp']['complete'])
        self.assertEqual([x['type'] for x in c], ['NCA (encrypted)', 'NCA (encrypted)', 'ticket'])
        self.assertEqual([x.get('name_matches_hash') for x in c], [True, False, None])
        self.assertFalse(r['cut.nsp']['complete'])
        self.assertIn('error', r['bad.nsp'])

    def test_romfs(self):
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(os.path.join(d, 'Data'))
            for fn, body in (('Data/a.toc', b'\x00\xd1\xce\x00' + bytes(60)), ('Data/b.cas', os.urandom(5000)), ('c', b'TEXT')):
                with open(os.path.join(d, fn), 'wb') as f:
                    f.write(body)
            r = romfs_report.profile(d)
        self.assertEqual(r['frostbite_layout_files'], {'.toc': 1, '.cas': 1})
        self.assertEqual(r['types']['(none)']['signatures'], {'TEXT': 1})
        self.assertGreater(r['types']['.cas']['entropy_mean'], 7.5)
        self.assertNotIn('a.toc', str(r))


if __name__ == '__main__':
    unittest.main()
