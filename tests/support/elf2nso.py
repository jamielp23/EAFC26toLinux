"""Wrap an AArch64 ELF shared object in an NSO0 container (test fixture).

The recompiler and the analysis tools take NSO files. This turns code we may freely use - our own test
programs, open-source libraries - into that container, so they can be exercised without any game file.

Image offsets are the ELF's own virtual addresses. The three NSO segments are the ELF's executable, read-only
and writable PT_LOADs; a word at image offset 4 points at a MOD0 header at the end of the data segment, as the
Switch loader expects. ELF inputs whose first load segment is not at address 0 are refused.

Usage: elf2nso.py <in.so> <out.nso> [--compress]
"""
import argparse
import hashlib
import struct

PT_LOAD, PT_DYNAMIC, PT_GNU_EH_FRAME = 1, 2, 0x6474E550
PF_X, PF_W = 1, 2
SHF_EXECINSTR = 4


def convert(elf, compress=False):
    if elf[:4] != b'\x7fELF' or elf[4] != 2 or struct.unpack_from('<H', elf, 18)[0] != 183:
        raise ValueError('not an ELF64 AArch64 file')
    phoff, = struct.unpack_from('<Q', elf, 32)
    phentsize, phnum = struct.unpack_from('<HH', elf, 54)
    loads, dynamic, eh_hdr = [], 0, (0, 0)
    for i in range(phnum):
        typ, flags, off, va, _pa, fsz, msz, _al = struct.unpack_from('<IIQQQQQQ', elf, phoff + i * phentsize)
        if typ == PT_LOAD:
            loads.append((va, flags, elf[off:off + fsz], msz))
        elif typ == PT_DYNAMIC:
            dynamic = va
        elif typ == PT_GNU_EH_FRAME:
            eh_hdr = (va, va + msz)

    def merge(parts):
        lo = min(p[0] for p in parts)
        buf = bytearray(max(p[0] + len(p[2]) for p in parts) - lo)
        for va, _f, data, _m in parts:
            buf[va - lo:va - lo + len(data)] = data
        return lo, buf, max(p[0] + p[3] for p in parts)

    text = merge([p for p in loads if p[1] & PF_X])
    ro_loads = [p for p in loads if not p[1] & (PF_X | PF_W)]
    if ro_loads:
        # (read-only loads often lie on both sides of the code: the hole gets the code itself, because loaders copy
        # this segment after the text and would otherwise blank it)
        inside = [p for p in loads if p[1] & PF_X and min(r[0] for r in ro_loads) < p[0] < max(r[0] for r in ro_loads)]
        ro = merge(ro_loads + inside)
    else:  # one R+X load holds both: the executable sections are the text, the whole load is also the read-only data
        ro = text
        shoff, = struct.unpack_from('<Q', elf, 40)
        shentsize, shnum = struct.unpack_from('<HH', elf, 58)
        code = []
        for i in range(shnum):
            flags, va, _off, size = struct.unpack_from('<QQQQ', elf, shoff + i * shentsize + 8)
            if flags & SHF_EXECINSTR:
                code.append((va, va + size))
        if not code:
            raise ValueError('no section headers to tell code from read-only data')
        lo, hi = min(c[0] for c in code), max(c[1] for c in code)
        text = (lo, ro[1][lo - ro[0]:hi - ro[0]], hi)
    data = merge([p for p in loads if p[1] & PF_W])
    if min(text[0], ro[0]) != 0:
        raise ValueError('image does not start at address 0')
    # (after the zero-initialised variables, which must not find the header in their place)
    data[1].extend(bytes((data[2] - data[0] + 7 & ~7) - len(data[1])))
    mod0 = data[0] + len(data[1])
    bss_end = mod0 + 28 + 0x1000  # (some memory that is not in the file, as in real modules)
    data[1].extend(b'MOD0' + struct.pack('<iiiiii', dynamic - mod0, 28, bss_end - mod0, eh_hdr[0] - mod0,
                                         eh_hdr[1] - mod0, 0))
    first = text if text[0] == 0 else ro
    struct.pack_into('<I', first[1], 4, mod0)  # overwrites part of the ELF identification: unused from here on

    segs = [text, ro, data]
    blobs = [bytes(s[1]) for s in segs]
    hashes = [hashlib.sha256(b).digest() for b in blobs]
    stored = blobs
    if compress:
        import lz4.block
        stored = [lz4.block.compress(b, store_size=False) for b in blobs]
    hdr = bytearray(0x100)
    struct.pack_into('<4sIII', hdr, 0, b'NSO0', 0, 0, (7 if compress else 0) | 0x38)
    off = 0x100
    for i, (s, blob, st) in enumerate(zip(segs, blobs, stored)):
        last = 0 if i < 2 else bss_end - (data[0] + len(data[1]))
        struct.pack_into('<IIII', hdr, 0x10 + i * 0x10, off, s[0], len(blob), last)
        struct.pack_into('<I', hdr, 0x60 + i * 4, len(st))
        hdr[0xA0 + i * 0x20:0xC0 + i * 0x20] = hashes[i]
        off += len(st)
    hdr[0x40:0x54] = hashlib.sha1(b''.join(blobs)).digest()
    return bytes(hdr) + b''.join(stored)


def to_nro(nso):
    """The same module as an NRO: the flat image behind a 0x80-byte header. `nso` is an uncompressed NSO file."""
    parts, end = [], 0
    for i in range(3):
        at, off, size = struct.unpack_from('<III', nso, 0x10 + i * 0x10)
        parts.append((off, size, nso[at:at + size]))
        end = max(end, off + size)
    b = bytearray(end)
    for off, _size, data in parts:
        b[off:off + len(data)] = data
    b[0x10:0x18] = b'NRO0' + bytes(4)
    struct.pack_into('<II6I', b, 0x18, end, 0, *(v for off, size, _d in parts for v in (off, size)))
    b[0x38:0x3C] = nso[0x3C:0x40]
    b[0x40:0x60] = nso[0x40:0x60]
    return bytes(b)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('elf')
    ap.add_argument('nso')
    ap.add_argument('--compress', action='store_true', help='LZ4 segments (needs the lz4 package)')
    a = ap.parse_args()
    with open(a.elf, 'rb') as f:
        out = convert(f.read(), a.compress)
    with open(a.nso, 'wb') as f:
        f.write(out)
