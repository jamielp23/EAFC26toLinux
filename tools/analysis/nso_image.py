"""NSO0 reader for analysis: standard library only (the lz4 package is used when present, for speed).

Differs from reference/LASRecomp/tools/nso.py, which was written for one game's two modules:
  - DT_RELR packed relocations are decoded (LASRecomp ignores them without a word);
  - the symbol count comes from DT_HASH or DT_GNU_HASH;
  - segment hashes are checked, so a damaged file is noticed;
  - frame descriptions give function *ranges*, not only starts.
"""
import array
import hashlib
import struct
import sys

DT = {'NEEDED': 1, 'PLTRELSZ': 2, 'HASH': 4, 'STRTAB': 5, 'SYMTAB': 6, 'RELA': 7, 'RELASZ': 8, 'INIT': 12,
      'FINI': 13, 'JMPREL': 23, 'INIT_ARRAY': 25, 'INIT_ARRAYSZ': 27, 'RELRSZ': 35, 'RELR': 36,
      'GNU_HASH': 0x6FFFFEF5}
R_NAMES = {257: 'ABS64', 1025: 'GLOB_DAT', 1026: 'JUMP_SLOT', 1027: 'RELATIVE', 1028: 'TLS_DTPMOD64',
           1029: 'TLS_DTPREL64', 1030: 'TLS_TPREL64', 1031: 'TLSDESC', 1032: 'IRELATIVE'}
SEGMENTS = ('text', 'rodata', 'data')


class NsoError(ValueError):
    pass


def lz4_block(src, size):
    """LZ4 block decompression."""
    try:
        import lz4.block
        return lz4.block.decompress(src, uncompressed_size=size)
    except ImportError:
        pass
    out, i, n = bytearray(), 0, len(src)
    while i < n:
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | src[i + 1] << 8
        i += 2
        if not 0 < off <= len(out):
            raise NsoError('corrupt LZ4 data')
        ml = token & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += 4
        at = len(out) - off
        if off >= ml:
            out += out[at:at + ml]
        else:
            chunk = bytes(out[at:])
            out += (chunk * (ml // off + 1))[:ml]
    return bytes(out)


class NsoImage:
    def __init__(self, raw):
        if raw[:4] != b'NSO0' or len(raw) < 0x100:
            raise NsoError('not an NSO0 file')
        flags, = struct.unpack_from('<I', raw, 0xC)
        self.build_id = raw[0x40:0x60].hex()
        self.segments, self.hash_ok, blobs = {}, {}, []
        for i, name in enumerate(SEGMENTS):
            file_off, mem_off, size, _ = struct.unpack_from('<IIII', raw, 0x10 + i * 0x10)
            stored, = struct.unpack_from('<I', raw, 0x60 + i * 4)
            blob = raw[file_off:file_off + stored]
            if len(blob) != stored:
                raise NsoError(f'{name}: file is truncated')
            if flags >> i & 1:
                blob = lz4_block(blob, size)
            if len(blob) != size:
                raise NsoError(f'{name}: {len(blob)} bytes, header says {size}')
            if flags >> (3 + i) & 1:
                self.hash_ok[name] = hashlib.sha256(blob).digest() == raw[0xA0 + i * 0x20:0xC0 + i * 0x20]
            self.segments[name] = (mem_off, size)
            blobs.append((mem_off, blob))
        self.compressed = bool(flags & 7)
        self.bss, = struct.unpack_from('<I', raw, 0x3C)
        self.size = max(o + len(b) for o, b in blobs) + self.bss
        self.image = bytearray(self.size)
        for off, blob in blobs:
            self.image[off:off + len(blob)] = blob
        self._dynamic()

    @classmethod
    def load(cls, path):
        with open(path, 'rb') as f:
            return cls(f.read())

    def u32(self, off): return struct.unpack_from('<I', self.image, off)[0]
    def u64(self, off): return struct.unpack_from('<Q', self.image, off)[0]

    def cstr(self, off):
        return self.image[off:self.image.index(0, off)].decode('utf-8', 'replace')

    def _dynamic(self):
        self.dyn, self.needed, self.syms, self.relocs, self.relr = {}, [], [], [], []
        self.eh_hdr = (0, 0)
        mod0 = self.u32(4)
        self.has_mod0 = self.image[mod0:mod0 + 4] == b'MOD0'
        if not self.has_mod0:
            return
        dynamic, _, _, eh0, eh1, _ = (mod0 + v for v in struct.unpack_from('<6i', self.image, mod0 + 4))
        self.eh_hdr = (eh0, eh1)
        needed, off = [], dynamic
        while off + 16 <= self.size:
            tag, val = self.u64(off), self.u64(off + 8)
            off += 16
            if tag == 0:
                break
            if tag == DT['NEEDED']:
                needed.append(val)
            self.dyn.setdefault(tag, val)
        d = self.dyn
        strtab = d.get(DT['STRTAB'], 0)
        self.needed = [self.cstr(strtab + n) for n in needed]
        for tab, size in (('RELA', 'RELASZ'), ('JMPREL', 'PLTRELSZ')):
            if DT[tab] in d:
                for i in range(d.get(DT[size], 0) // 24):
                    at, info, add = struct.unpack_from('<QQq', self.image, d[DT[tab]] + i * 24)
                    self.relocs.append((at, info & 0xFFFFFFFF, info >> 32, add))
        if DT['RELR'] in d:
            self._relr(d[DT['RELR']], d.get(DT['RELRSZ'], 0) // 8)
        self.hash_kind = '+'.join(k for k in ('HASH', 'GNU_HASH') if DT[k] in d) or 'none'
        if DT['SYMTAB'] in d:
            for i in range(self._nsyms()):
                name, info, _o, shndx, value, size = struct.unpack_from('<IBBHQQ', self.image, d[DT['SYMTAB']] + i * 24)
                self.syms.append((self.cstr(strtab + name), info, shndx, value, size))

    def _relr(self, table, count):
        """Addresses holding a base-relative pointer (the addend is the word already there)."""
        where = 0
        for i in range(count):
            e = self.u64(table + i * 8)
            if e & 1:
                for bit in range(63):
                    if e >> (bit + 1) & 1:
                        self.relr.append(where + bit * 8)
                where += 63 * 8
            else:
                self.relr.append(e)
                where = e + 8

    def _nsyms(self):
        d = self.dyn
        if DT['HASH'] in d:
            return self.u32(d[DT['HASH']] + 4)
        n = max((r[2] for r in self.relocs), default=-1) + 1
        if DT['GNU_HASH'] in d:
            h = d[DT['GNU_HASH']]
            nbuckets, symoffset, bloom, _ = struct.unpack_from('<4I', self.image, h)
            buckets = h + 16 + bloom * 8
            last = max(struct.unpack_from(f'<{nbuckets}I', self.image, buckets), default=0)
            n = max(n, symoffset)
            if last >= symoffset:
                chain = buckets + nbuckets * 4
                while not self.u32(chain + (last - symoffset) * 4) & 1:
                    last += 1
                n = max(n, last + 1)
        return n

    def imports(self): return [s for s in self.syms if s[0] and not s[2]]
    def exports(self): return [s for s in self.syms if s[0] and s[2]]

    def pointers(self):
        """Targets of every base-relative pointer in the image."""
        out = [add for _at, typ, _s, add in self.relocs if typ == 1027]
        out += [self.u64(at) for at in self.relr]
        return out

    def words(self):
        """The text segment as 32-bit instruction words."""
        off, size = self.segments['text']
        w = array.array('I')
        assert w.itemsize == 4
        w.frombytes(bytes(self.image[off:off + (size & ~3)]))
        if sys.byteorder == 'big':
            w.byteswap()
        return w

    def fde_ranges(self):
        """(start, end) of each function with a frame description, sorted."""
        img, hdr = self.image, self.eh_hdr[0]
        if not self.has_mod0 or not 0 < hdr < len(img) - 12 or self.eh_hdr[1] <= hdr or img[hdr] != 1:
            return []
        if bytes(img[hdr + 1:hdr + 4]) != b'\x1b\x03\x3b':  # what every current linker writes
            raise NsoError('unusual .eh_frame_hdr encoding ' + img[hdr + 1:hdr + 4].hex())
        count = self.u32(hdr + 8)
        table = struct.unpack_from(f'<{count * 2}i', img, hdr + 12)
        out = []
        for i in range(count):
            start, fde = hdr + table[2 * i], hdr + table[2 * i + 1]
            # length, CIE pointer, pc begin, pc range: 4 bytes each (sdata4 | pcrel, the same assumption)
            out.append((start, start + self.u32(fde + 12)))
        return sorted(out)
