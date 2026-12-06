import struct, sys, zlib, re


def images(path):
    d = open(path, 'rb').read()
    magic, = struct.unpack_from('<I', d, 0)
    assert magic == 0x414d5858, hex(magic)
    ver, nplugins = struct.unpack_from('<HB', d, 4)
    off = 7
    out = []
    for _ in range(nplugins):
        cellsize, disksize, imagesize, memsize, dataofs = struct.unpack_from('<BIIII', d, off)
        off += 17
        out.append(zlib.decompress(d[dataofs:dataofs + disksize]))
    return out


def unpack_cells(img):
    """AMX stores unpacked strings as one 32-bit cell per char. Rebuild the ASCII."""
    n = len(img) // 4
    cells = struct.unpack_from('<%dI' % n, img, 0)
    return bytes((c & 0xFF) if 32 <= (c & 0xFF) < 127 and c < 128 else 0 for c in cells)


for path in sys.argv[1:]:
    print('===== %s =====' % path)
    for img in images(path):
        flat = unpack_cells(img)
        both = img + b'\x00' + flat
        pats = [
            ('PLUGIN_VERSION-ish x.y.z', rb'\b\d+\.\d+\.\d+\b'),
            ('git sha 7-8 hex', rb'\b[0-9a-f]{7,8}(-dirty|-unverified)?\b'),
            ('build time', rb'\d{4}-\d{2}-\d{2}T\d{2}:\d{2}Z'),
        ]
        for label, p in pats:
            hits = sorted(set(m.group(0).decode('ascii', 'replace')
                              for m in re.finditer(p, both)))
            print('  %-26s %s' % (label + ':', hits[:40]))
        for tok in [b'KSC', b'SCHEMA', b'contract', b'KTP_MATCH', b'stats_capture',
                    b'ktp_shot', b'schema']:
            c = both.count(tok)
            if c:
                print('  token %-16s x%d' % (tok.decode(), c))
        # dump ascii runs containing a version-looking token, for context
        runs = re.findall(rb'[ -~]{6,}', flat)
        interesting = [r.decode() for r in runs
                       if re.search(rb'\d+\.\d+\.\d+|[0-9a-f]{7}\b', r)]
        print('  --- unpacked-string runs with a version/sha look ---')
        for r in sorted(set(interesting))[:25]:
            print('     %r' % r)
