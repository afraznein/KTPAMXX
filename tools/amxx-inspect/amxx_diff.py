"""Diff the natives and publics of two compiled .amxx plugins.

    python amxx_diff.py <a.amxx> <b.amxx>

Answers "does this build call anything the live one does not" without a server.
"""
import struct
import sys
import zlib


def image(path):
    raw = open(path, 'rb').read()
    magic, = struct.unpack_from('<I', raw, 0)
    if magic != 0x414D5858:
        sys.exit('%s: not an .amxx file (magic %s)' % (path, hex(magic)))
    _ver, nplugins = struct.unpack_from('<HB', raw, 4)
    off = 7
    parts = []
    for _ in range(nplugins):
        _cellsize, disksize, _imagesize, _memsize, dataofs = struct.unpack_from('<BIIII', raw, off)
        off += 17
        parts.append(zlib.decompress(raw[dataofs:dataofs + disksize]))
    return b''.join(parts)


def tables(img):
    _size, _magic, _fv, _av, _flags, defsize = struct.unpack_from('<IHBBhh', img, 0)
    _cod, _dat, _hea, _stp, _cip, publics, natives, libraries = struct.unpack_from('<8i', img, 12)

    def names(start, end):
        out = []
        for o in range(start, end, defsize):
            _addr, nameofs = struct.unpack_from('<II', img, o)
            out.append(img[nameofs:img.index(b'\0', nameofs)].decode('latin1'))
        return set(out)

    return names(publics, natives), names(natives, libraries)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    a, b = sys.argv[1], sys.argv[2]
    pa, na = tables(image(a))
    pb, nb = tables(image(b))
    print('A = %s\nB = %s' % (a, b))
    print('natives  %d / %d' % (len(na), len(nb)))
    print('publics  %d / %d' % (len(pa), len(pb)))
    for label, only in (('natives only in A', na - nb), ('natives only in B', nb - na),
                        ('publics only in A', pa - pb), ('publics only in B', pb - pa)):
        print('--- %s (%d)' % (label, len(only)))
        for name in sorted(only):
            print('   ' + name)


if __name__ == '__main__':
    main()
