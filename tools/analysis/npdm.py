"""main.npdm: what the process may use - title ID, address space, services, supervisor calls."""
import struct


def parse(b):
    if b[:4] != b'META':
        raise ValueError('not an NPDM file')
    flags = b[0xC]
    out = {
        'name': b[0x20:0x30].rstrip(b'\0').decode('ascii', 'replace'),
        'is_64bit': bool(flags & 1),
        'address_space': {0: '32-bit', 1: '36-bit', 2: '32-bit without reserved', 3: '39-bit'}.get(flags >> 1 & 7, flags),
        'main_thread_stack': struct.unpack_from('<I', b, 0x1C)[0],
        'system_resource_size': struct.unpack_from('<I', b, 0x14)[0],
    }
    aci, = struct.unpack_from('<I', b, 0x70)
    if b[aci:aci + 4] != b'ACI0':
        raise ValueError('ACI0 not found')
    out['title_id'] = f'{struct.unpack_from("<Q", b, aci + 0x10)[0]:016X}'
    sac, sac_size, kc, kc_size = struct.unpack_from('<4I', b, aci + 0x28)
    services, p, end = [], aci + sac, aci + sac + sac_size
    while p < end:
        n = (b[p] & 7) + 1
        services.append(b[p + 1:p + 1 + n].decode('ascii', 'replace') + (' (host)' if b[p] & 0x80 else ''))
        p += 1 + n
    out['services'] = sorted(services)
    svcs = set()
    for i in range(kc_size // 4):
        d, = struct.unpack_from('<I', b, aci + kc + i * 4)
        kind = (~d & (d + 1)).bit_length() - 1  # trailing one bits
        if kind == 4:  # supervisor calls: 24 at a time
            svcs |= {(d >> 29) * 24 + k for k in range(24) if d >> (5 + k) & 1}
        elif kind == 14:
            out['kernel_version'] = f'{d >> 19}.{d >> 15 & 15}'
        elif kind == 15:
            out['handle_table_size'] = d >> 16 & 0x3FF
    out['svcs'] = sorted(svcs)
    return out
