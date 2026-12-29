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
import code_scan  # noqa: E402
import exefs_report  # noqa: E402
import inventory  # noqa: E402
import npdm  # noqa: E402
import romfs_report  # noqa: E402
from elf2nso import convert, to_nro  # noqa: E402
from nso_image import ElfImage, NroImage, NsoError, NsoImage, lz4_block, open_module  # noqa: E402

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


# A renderer module as the NVN C++ header makes them: one pointer per function, all stored at start-up, some called.
RENDERER = r'''
typedef void (*Fn)(void);
#define V(n, l) Fn n __asm__("_ZN3nvn" #l "pfncpp_" #n "E")
V(nvnQueueSubmitCommands, 29); V(nvnCommandBufferSetPatchSize, 35); V(nvnDeviceNeverCalled, 27);
extern Fn nvnBootstrapLoader(const char *);
__attribute__((noinline)) void load_all(void) {
    nvnQueueSubmitCommands = nvnBootstrapLoader("nvnQueueSubmitCommands");
    nvnCommandBufferSetPatchSize = nvnBootstrapLoader("nvnCommandBufferSetPatchSize");
    nvnDeviceNeverCalled = nvnBootstrapLoader("nvnDeviceNeverCalled");
}
__attribute__((noinline)) static int hidden(int x) { __asm__ volatile("nop"); return x * 3; }
int draw(int x) { nvnQueueSubmitCommands(); nvnCommandBufferSetPatchSize(); return hidden(x) + hidden(x + 1); }
int pick(int i, int x) {
    switch (i) { case 0: return x * 7; case 1: return x ^ 91; case 2: return x / 3; case 3: return hidden(x); case 4: return x << 5;
                 case 5: return x % 11; case 6: return -x; case 7: return x & 77; case 8: return x | 1234;
                 case 9: return x * 19; case 10: return x / 13; case 11: return x % 29; case 12: return x ^ 3; case 13: return ~x;
                 case 14: return x - 5; case 15: return x * x; case 16: return hidden(x - 1); case 17: return x >> 3; default: return 0; }
}
'''


def renderer(folder, *flags):
    src, so = os.path.join(folder, 'r.c'), os.path.join(folder, 'r.so')
    with open(src, 'w') as f:
        f.write(RENDERER)
    subprocess.run(['clang', '--target=aarch64-linux-gnu', '-mcpu=cortex-a57', '-O2', '-fPIC', '-shared', '-nostdlib', '-fuse-ld=lld',
                    '-fno-asynchronous-unwind-tables', *flags, src, '-o', so], check=True)
    with open(so, 'rb') as f:
        return f.read()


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


class Modules(unittest.TestCase):
    def test_same_module_in_three_formats(self):
        for flags in ((), ('-fvisibility=hidden', '-Wl,--pack-dyn-relocs=relr')):
            with tempfile.TemporaryDirectory() as d:
                elf = renderer(d, *flags)
            a = open_module(convert(elf))
            b, c = open_module(to_nro(convert(elf))), open_module(elf)
            self.assertEqual([type(x) for x in (a, b, c)], [NsoImage, NroImage, ElfImage])
            self.assertEqual(b.syms, a.syms)
            self.assertEqual(c.syms, a.syms)
            self.assertEqual(sorted(c.pointers()), sorted(a.pointers()))
            self.assertIn('hidden', [s[0] for s in c.static_syms])
            words, lo = c.words(), c.segments['text'][0]
            pairs = list(code_scan.address_pairs(words, lo))
            starts = set().union(*code_scan.function_starts(words, lo, c.pointers(), pairs)[:3], (x[3] for x in c.syms))
            names, used = code_scan.nvn_use(c, words, lo, starts)
            self.assertEqual(names, ['nvnCommandBufferSetPatchSize', 'nvnDeviceNeverCalled', 'nvnQueueSubmitCommands'])
            self.assertEqual(used, ['nvnCommandBufferSetPatchSize', 'nvnQueueSubmitCommands'])
            hidden = next(s[3] for s in c.static_syms if s[0] == 'hidden')
            self.assertIn(hidden, code_scan.function_starts(words, lo, c.pointers(), pairs)[0])
        self.assertIsNone(open_module(b'junk' * 100))

    def test_one_base_for_several_function_pointers(self):
        class Fake:
            syms, relocs, relr = [(f'_ZN3nvn9pfncpp_nvn{x}E', 1, 1, 0x5000 + i * 8, 8) for i, x in enumerate('ABCDEF')], [], []
        words = [0x90000028] + [0xD503201F] * 20        # adrp x8, 4 pages on; nops
        words += [0xF9400109, 0xF900050A,               # ldr x9, [x8]; str x10, [x8, #8]
                  0xF940090B,                           # ldr x11, [x8, #16]
                  0xAA0803F3, 0xD63F0120, 0xF9400E6C,   # mov x19, x8; blr x9; ldr x12, [x19, #24]
                  0xF940110D,                           # ldr x13, [x8, #32]: x8 did not survive the call
                  0xD65F03C0, 0xF9401668]               # ret; next function: ldr x8, [x19, #40]
        starts = {0x1000, 0x1000 + (len(words) - 1) * 4}
        self.assertEqual(code_scan.nvn_use(Fake, words, 0x1000, starts)[1], ['nvnA', 'nvnC', 'nvnD'])

    def test_jump_table(self):
        with tempfile.TemporaryDirectory() as d:
            n = open_module(renderer(d))
        kinds = code_scan.indirect_branches(n.words())
        self.assertEqual(sum(v for k, v in kinds.items() if k.startswith('jump table')), 1, kinds)

    def test_modules_in_the_romfs(self):
        with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as exefs, tempfile.TemporaryDirectory() as romfs:
            elf = renderer(d)
            module = to_nro(convert(elf))
            with open(os.path.join(exefs, 'main'), 'wb') as f:
                f.write(guest(d))
            nrr = bytearray(0x370)
            nrr[:4] = b'NRR0'
            struct.pack_into('<QIIII', nrr, 0x330, 0x0100000000001234, len(nrr), 0, 0x350, 1)
            nrr[0x350:] = hashlib.sha256(module).digest()
            for fn, body in (('r.nro', module), ('r.nrs', elf), ('r.nrr', nrr), ('._r.nro', b'junk')):
                with open(os.path.join(romfs, fn), 'wb') as f:
                    f.write(body)
            r = exefs_report.build(exefs, exefs_report.lasrecomp_info(os.path.join(ROOT, 'reference', 'LASRecomp')), romfs)
        self.assertEqual(list(r['modules']), ['main', 'r.nro', 'r.nrs'])
        self.assertEqual(r['errors'], {})
        self.assertEqual(r['module_lists']['r.nrr'], {'program_id': '0100000000001234', 'entries': 1, 'found': ['r.nro']})
        self.assertEqual(r['modules']['r.nro']['code']['nvn_used'], ['nvnCommandBufferSetPatchSize', 'nvnQueueSubmitCommands'])
        self.assertIn('loaded by code: 2', exefs_report.markdown(r))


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
        self.assertEqual(m['code']['lasrecomp_unsupported']['reasons']['ldst reg atomic/pac'], 1)
        self.assertEqual(m['code']['foreign_cpu_instructions_among_code'], {'v8.1 atomic (LDADD/SWP..)': 1})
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
