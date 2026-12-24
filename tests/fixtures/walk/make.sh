#!/bin/sh
# platform: macOS-only -- writes the committed fixtures with python3 -I's zipfile; tests only read them
# usage: sh tests/fixtures/walk/make.sh   (from anywhere; rewrites every fixture beside it but electron-asar-4.3.4.asar, see README.md,
#   and tests/fixtures/verdict's zips, of trees tests/lib/verdict-trees.sh builds with clang22)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$here/../../.." && pwd)
. "$ROOT/tests/lib/toolchain.sh"
. "$ROOT/tests/lib/verdict-trees.sh"
trees=$(mktemp -d "${TMPDIR:-/tmp}/verdict-trees.XXXXXX")
trap 'rc=$?; rm -rf "$trees"; exit $rc' EXIT
vt_system "$trees/sys"
vt_parity "$trees/sys" "$trees/parity"
vt_app_links "$trees/sys" "$trees/app"
vt_jni "$trees/sys" "$trees/jni"
vt_misaligned_chain "$trees/sys" "$trees/mis"
mkdir -p "$here/../verdict"
python3 -I - "$here" "$here/../../fixture.macho" "$trees" "$here/../verdict" <<'PY'
import io, json, os, struct, sys, zipfile, zlib

out, macho = sys.argv[1], open(sys.argv[2], 'rb').read()
trees, vout = sys.argv[3], sys.argv[4]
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

def zl(members):
    """members: (name, bytes, is_link); a link is stored with its target as the data, as zip -y does."""
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w') as z:
        for name, data, is_link in members:
            i = zipfile.ZipInfo(name, EPOCH)
            i.compress_type = S
            i.create_system = 3
            i.external_attr = (0o120755 if is_link else 0o100644) << 16
            z.writestr(i, data)
    return b.getvalue()

put('links.zip', zl([('F.framework/Versions/A/F', macho, False), ('F.framework/Versions/Current', b'A', True),
                     ('F.framework/F', b'Versions/Current/F', True)]))
put('links-escape.zip', zl([('d/x', b'x\n', False), ('d/up', b'../../etc/passwd', True), ('d/abs', b'/etc/passwd', True),
                            ('d/ok', b'x', True), ('ca', b'cb', True), ('cb', b'ca', True),
                            ('a/l', b'../b', True), ('b/l', b'../a', True)]))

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
def asar(files, data, raw_json=None, pad=True):
    """An ASAR: the size pickle, the header pickle holding the JSON index, then
    data. files is the index's "files" object, unless raw_json gives the whole
    index (for duplicate keys and escapes json.dumps will not write)."""
    j = (raw_json or json.dumps({'files': files}, separators=(',', ':'))).encode()
    payload = struct.pack('<I', len(j)) + j
    if pad:
        payload += b'\0' * (-len(payload) % 4)
    header = struct.pack('<I', len(payload)) + payload
    return struct.pack('<II', 4, len(header)) + header + data

class Blob:
    def __init__(self):
        self.b = b''
    def add(self, data, **extra):
        e = {'size': len(data), 'offset': str(len(self.b))}
        self.b += data
        e.update(extra)
        return e

tiny_macho = struct.pack('<I', 0xfeedfacf) + bytes(28)
bl = Blob()
a_js = bl.add(b'console.log("a")\n', integrity={'algorithm': 'SHA256', 'hash': '00', 'blockSize': 4194304, 'blocks': ['00']})
members = {'dir': {'files': {'a.js': a_js}}, 'top.txt': bl.add(b'top\n', executable=True), 'lib.dylib': bl.add(tiny_macho)}
members['inner.zip'] = bl.add(zf([('leaf.txt', b'leaf in an asar\n', S)]))
members_asar = asar(members, bl.b)
put('members.asar', members_asar)

bl = Blob()
put('links.asar', asar({'dir': {'files': {'a.js': bl.add(b'a\n'), 'back': {'link': 'dir'}}}, 'alias': {'link': 'dir/a.js'},
                        'dot': {'link': './dir/../dir/a.js'}, 'up': {'link': '../x'}, 'abs': {'link': '/etc/passwd'},
                        'gone': {'link': 'nope'}, 'self': {'link': 'self'}, 'todir': {'link': 'dir'}, 'ca': {'link': 'cb'}, 'cb': {'link': 'ca'},
                        'viaup': {'link': 'up'}}, bl.b))

bl = Blob()
unpacked_asar = asar({'dir': {'files': {'u.txt': {'size': 99, 'unpacked': True}}},
                      'native.node': {'size': 4000, 'unpacked': True, 'executable': True}, 'p.txt': bl.add(b'packed\n')},
                     bl.b, pad=False)
put('unpacked.asar', unpacked_asar)

put('range.asar', asar({'ok': {'size': 3, 'offset': '0'}, 'numoff': {'size': 3, 'offset': 0}, 'edge': {'size': 0, 'offset': '3'},
                        'past': {'size': 0, 'offset': '4'}, 'far': {'size': 1, 'offset': '100'}, 'long': {'size': 100, 'offset': '0'},
                        'big': {'size': 1, 'offset': '99999999999999999999'}, 'neg': {'size': -1, 'offset': '0'},
                        'nosize': {'offset': '0'}, 'notobj': 5}, b'ok\n'))

put('hostile.asar', asar(None, b'ABC', raw_json=r'{"files":{"..":{"files":{"x":{"size":4,"unpacked":true}}},'
    r'"d":{"files":{"..":{"files":{"y":{"size":2,"unpacked":true}}}}},"a!b":{"size":1,"offset":"0"},'
    r'"":{"size":1,"offset":"0"},"n\u0000ul":{"size":1,"offset":"0"},"/abs":{"size":1,"offset":"0"},'
    r'"s/l":{"size":1,"offset":"0"},"e\u0301":{"size":1,"offset":"1"},"\ud83d\ude00":{"size":1,"offset":"2"},'
    r'"q\"\\\t":{"size":1,"offset":"0"},"dup":{"size":1,"offset":"0"},"dup":{"size":1,"offset":"1"},'
    r'"bad\u0000dir":{"files":{"inner":{"size":1,"offset":"0"}}}}}'))

put('asar-in.zip', zf([('app.asar', unpacked_asar, S), ('m.asar', members_asar, D)]))
# The same ASAR beside its .asar.unpacked files, in one zip: what the verdict judges at the sibling's address.
put('asar-unpacked-in.zip', zf([('app.asar', unpacked_asar, S), ('app.asar.unpacked/dir/u.txt', b'u' * 99, S),
                                ('app.asar.unpacked/native.node', bytes(4000), D)]))
# Three members named a.dylib, an x86_64 MH_DYLIB header: the second and third are each a duplicate name.
x86_dylib = struct.pack('<IiiIIIII', 0xfeedfacf, 0x01000007, 3, 6, 0, 0, 0, 0)
put('dup-dylib.zip', raw([{'name': b'a.dylib', 'data': x86_dylib} for _ in range(3)]))
# An x86_64 dylib under a directory 15 levels of 60 bytes deep, about 915 bytes: past a Mac's PATH_MAX under a long TMPDIR.
deep_dir = '/'.join(['d' * 60] * 15)
put('deep-path.zip', zf([(deep_dir + '/', b'', S), (deep_dir + '/x.dylib', x86_dylib, S)]))
# A directory and a dylib whose names differ only in case.
put('case-clash.zip', zf([('D.DYLIB/', b'', S), ('d.dylib', x86_dylib, S)]))
# Members of kinds no check covers.
put('out-of-scope.zip', zf([('A.class', b'\xca\xfe\xba\xbe\x00\x00\x00\x34', S), ('b.js', b'1\n', S), ('c.png', b'\x89PNG\r\n', S)]))

# fixture.macho's bytes as both slices: the walker names a slice by its fat entry, not its contents.
up = lambda n: -(-n // 4096) * 4096
fat_slices = [(0x01000007, 3, 4096), (0x0100000c, 0, 4096 + up(len(macho)))]
fat = struct.pack('>II', 0xcafebabe, len(fat_slices))
for cpu, sub, off in fat_slices:
    fat += struct.pack('>iiIII', cpu, sub, off, len(macho), 12)
for cpu, sub, off in fat_slices:
    fat += bytes(off - len(fat)) + macho
put('fat.macho', fat)

def ar_member(name, data):
    if len(name) > 16:   # BSD's #1/N: the name, NUL-padded as ld64 writes it, leads the data
        padded = name + b'\0' * (-len(name) % 8)
        name, data = b'#1/%d' % len(padded), padded + data
    h = name.ljust(16) + b'0'.ljust(12) + b'0'.ljust(6) + b'0'.ljust(6) + b'100644'.ljust(8) + str(len(data)).encode().ljust(10) + b'`\n'
    return h + data + (b'\n' if len(data) % 2 else b'')
put('lib.a', b'!<arch>\n' + ar_member(b'x.o', macho) + ar_member(b'long-member-name.txt', b'text in an archive\n'))

def tree_zip(top, names):
    """A zip of the trees `names` under `top`, as zip -ry writes one: each directory, file and link, in bytewise order
    of its path; a link stored as its target."""
    paths = []
    for name in names:
        for d, dirs, files in os.walk(os.path.join(top, name)):
            rel = os.path.relpath(d, top)
            paths.append(rel + '/')
            for f in dirs + files:
                p = os.path.join(d, f)
                if os.path.islink(p) or not os.path.isdir(p):
                    paths.append(os.path.relpath(p, top))
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w') as z:
        for rel in sorted(set(paths)):
            p = os.path.join(top, rel)
            i = zipfile.ZipInfo(rel, EPOCH)
            i.create_system = 3
            i.compress_type = S
            if rel.endswith('/'):
                i.external_attr = 0o40755 << 16 | 0x10
                z.writestr(i, b'')
            elif os.path.islink(p):
                i.external_attr = 0o120755 << 16
                z.writestr(i, os.readlink(p).encode())
            else:
                i.external_attr = 0o100755 << 16
                z.writestr(i, open(p, 'rb').read())
    return b.getvalue()

def vput(name, data):
    with open(vout + '/' + name, 'wb') as f:
        f.write(data)

vput('app-links.zip', tree_zip(trees + '/app', ['X.app']))
vput('parity.zip', tree_zip(trees + '/parity', ['t']))
vput('jni.jar', tree_zip(trees + '/jni', ['lib']))
vput('misaligned-chain.dylib', open(trees + '/mis/libmis.dylib', 'rb').read())
PY
