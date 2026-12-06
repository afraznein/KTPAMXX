import struct, sys, zlib

def load_amx(path):
    d = open(path, 'rb').read()
    magic, = struct.unpack_from('<I', d, 0)
    assert magic == 0x414d5858, hex(magic)          # 'XXMA' on disk = AMXX
    ver, nplugins = struct.unpack_from('<HB', d, 4)
    out = []
    off = 7
    for i in range(nplugins):
        cellsize, disksize, imagesize, memsize, dataofs = struct.unpack_from('<BIIII', d, off)
        off += 17
        blob = d[dataofs:dataofs + disksize]
        img = zlib.decompress(blob)
        out.append((cellsize, img))
    return ver, out

def natives(img):
    # amx_header
    (size, amagic, fver, aver, flags, defsize, cod, dat, hea, stp, cip,
     publics, nat, libs, pubvars, tags, nametable) = struct.unpack_from('<IHBBhhiiiiiiiiiii', img, 0)
    assert amagic in (0xF1E0, 0xF1E1, 0xF1E2), hex(amagic)
    names = []
    for p in range(nat, libs, defsize):
        addr, nameofs = struct.unpack_from('<II', img, p)
        end = img.index(b'\0', nameofs)
        names.append(img[nameofs:end].decode('ascii'))
    pubs = []
    for p in range(publics, nat, defsize):
        addr, nameofs = struct.unpack_from('<II', img, p)
        end = img.index(b'\0', nameofs)
        pubs.append(img[nameofs:end].decode('ascii'))
    return names, pubs

for path in sys.argv[1:]:
    ver, plugins = load_amx(path)
    print('== %s (AMXX file version %d, %d plugin section(s)) ==' % (path, ver, len(plugins)))
    for cellsize, img in plugins:
        n, p = natives(img)
        print('cellsize=%d  natives=%d  publics=%d' % (cellsize, len(n), len(p)))
        print('--- ALL NATIVES ---')
        for x in sorted(n):
            print('   ' + x)
        print('--- dodx_ NATIVES ---')
        for x in sorted(x for x in n if x.startswith('dodx_')):
            print('   ' + x)
