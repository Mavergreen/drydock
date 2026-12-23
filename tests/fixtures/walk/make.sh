#!/bin/sh
# platform: macOS-only -- writes the committed fixtures with python3 -I's zipfile; tests only read them
# usage: sh tests/fixtures/walk/make.sh   (from anywhere; rewrites the *.zip and *.jar beside it)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
python3 -I - "$here" "$here/../../fixture.macho" <<'PY'
import io, struct, sys, zipfile, zlib

out, macho = sys.argv[1], open(sys.argv[2], 'rb').read()
EPOCH = (1980, 1, 1, 0, 0, 0)

def put(name, data):
    with open(out + '/' + name, 'wb') as f:
        f.write(data)

def zf(members, prefix_mode=None):
    """members: (name, bytes, ZIP_STORED|ZIP_DEFLATED); a name ending '/' is a directory."""
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w') as z:
        for name, data, method in members:
            i = zipfile.ZipInfo(name, EPOCH)
            i.compress_type = method
            i.external_attr = (0o40755 << 16 | 0x10) if name.endswith('/') else 0o100644 << 16
            z.writestr(i, data, compresslevel=9)
    return b.getvalue()

def deflate(data):
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    return c.compress(data) + c.flush()

def raw(entries, zip64=False):
    """A zip written field by field, for what zipfile will not write: zip64 forced
    everywhere, NUL and empty names, duplicates, wrong CRCs, odd methods, lying sizes.
    entries: dicts with name (bytes), data, and optional method, flags, crc, usize, and
    lho, the index of the entry whose local header the central directory points to, and
    cextra, the central directory's extra field."""
    body, cd, starts = b'', b'', []
    for e in entries:
        starts.append(len(body))
        data, method = e['data'], e.get('method', 0)
        comp = deflate(data) if method == 8 else data
        crc = e.get('crc', zlib.crc32(data))
        usize, csize, flags = e.get('usize', len(data)), len(comp), e.get('flags', 0)
        lho = starts[e['lho']] if 'lho' in e else len(body)
        name = e['name']
        if zip64:
            lx = struct.pack('<HHQQ', 1, 16, usize, csize)
            cx = struct.pack('<HHQQQ', 1, 24, usize, csize, lho)
            lu = lc = cu = cc = clho = 0xffffffff
        else:
            lx, cx = b'', e.get('cextra', b'')
            lu, lc, cu, cc, clho = usize, csize, usize, csize, lho
        ver = 45 if zip64 else 20
        body += struct.pack('<IHHHHHIIIHH', 0x04034b50, ver, flags, method, 0, 0x21, crc, lc, lu, len(name), len(lx)) + name + lx + comp
        cd += struct.pack('<IHHHHHHIIIHHHHHII', 0x02014b50, 0x0300 | ver, ver, flags, method, 0, 0x21, crc, cc, cu,
                          len(name), len(cx), 0, 0, 0, 0o100644 << 16, clho) + name + cx
    n, cdoff = len(entries), len(body)
    tail = b''
    if zip64:
        e64 = len(body) + len(cd)
        tail += struct.pack('<IQHHIIQQQQ', 0x06064b50, 44, 45, 45, 0, 0, n, n, len(cd), cdoff)
        tail += struct.pack('<IIQI', 0x07064b50, 0, e64, 1)
        tail += struct.pack('<IHHHHIIH', 0x06054b50, 0, 0, 0xffff, 0xffff, 0xffffffff, 0xffffffff, 0)
    else:
        tail += struct.pack('<IHHHHIIH', 0x06054b50, 0, 0, n, n, len(cd), cdoff, 0)
    return body + cd + tail

S, D = zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED

put('stored-and-deflate.zip', zf([('a.txt', b'stored text\n', S), ('b.txt', b'deflated text, ' * 40 + b'\n', D)]))

inner = zf([('lib/', b'', S), ('lib/x.dylib', macho, D)])
put('outer.jar', zf([('META-INF/MANIFEST.MF', b'Manifest-Version: 1.0\r\n\r\n', D), ('inner.jar', inner, S)]))

put('zip64.zip', raw([{'name': b'z.txt', 'data': b'zip64 member, ' * 20, 'method': 8}], zip64=True))

two = zf([('one.txt', b'the first member\n', S), ('two.txt', b'the second member, ' * 10, D)])
stub = b'#!/bin/sh\n# platform: host-agnostic -- a launcher stub before a zip; a walker fixture, never run\nexit 0\n'
put('prefixed.zip', stub + two)
b = io.BytesIO(stub)
with zipfile.ZipFile(b, 'a') as z:   # appended: offsets count from the file's start
    for name, data, method in (('one.txt', b'the first member\n', S), ('two.txt', b'the second member, ' * 10, D)):
        i = zipfile.ZipInfo(name, EPOCH)
        i.compress_type = method
        i.external_attr = 0o100644 << 16
        z.writestr(i, data, compresslevel=9)
put('prefixed-adjusted.zip', b.getvalue())

put('hostile.zip', raw([{'name': n, 'data': n + b'\n'} for n in (b'../x', b'/abs', b'a\0b', b'', b'a!b')]))

put('bomb.zip', zf([('bomb.bin', bytes(4 << 20), D), ('sib.txt', b'a sibling\n', S)]))

level = zf([('leaf.txt', b'leaf\n', S)])
for k in range(9, 0, -1):
    members = [('d%d.zip' % k, level, S)]
    if k == 9:
        members.append(('sib.txt', b'beside d9\n', S))
    level = zf(members)
put('deep.zip', level)

put('dup.zip', raw([{'name': b'same.txt', 'data': b'first\n'}, {'name': b'same.txt', 'data': b'second\n'}]))

cut = zf([('big.txt', b'a member cut short ' * 20, S), ('after.txt', b'after\n', S)])
put('truncated.zip', cut[0:120])
put('truncated-inside.zip', zf([('cut.zip', cut[0:120], S), ('ok.txt', b'still visited\n', S)]))

put('crossed.zip', raw([{'name': b'a.txt', 'data': b'member a\n'}, {'name': b'b.txt', 'data': b'member b\n', 'lho': 0}]))

put('member-problems.zip', raw([
    {'name': b'crc.txt', 'data': b'checked\n', 'crc': 0x12345678},
    {'name': b'm12.bin', 'data': b'bzip2, say\n', 'method': 12},
    {'name': b'enc.bin', 'data': b'secret\n', 'flags': 1},
    {'name': b'lies.txt', 'data': b'longer than it says, ' * 8, 'method': 8, 'usize': 10},
    {'name': b'extra.txt', 'data': b'its extra field overruns\n', 'cextra': struct.pack('<HH', 1, 0xffff)},
    {'name': b'ok.txt', 'data': b'fine\n', 'method': 8},
]))
PY
