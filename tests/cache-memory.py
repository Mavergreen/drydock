#!/usr/bin/python
# platform: macOS-only -- Mac OS X 10.9's python 2.7, run as "VERSIONER_PYTHON_PREFER_32_BIT=yes for i386": which bytes does a process really get?
#   usage: memcheck.py MANIFEST...
#   Loads each manifest's target as dyld gives it (shared cache or file) and compares its memory with each hunk of this
#   arch. Header and load-command hunks are skipped: the cache rewrites those. One line per target.
import ctypes, struct, sys
is64 = sys.maxsize > 2**32
arch = is64 and 'x86_64' or 'i386'
d = ctypes.CDLL(None)
d._dyld_get_image_name.restype = ctypes.c_char_p
d._dyld_get_image_header.restype = ctypes.c_void_p
LC, HDR = (is64 and (0x19, 32) or (1, 28))
def segs(cmds, n):
    out, o = [], 0
    for _ in range(n):
        c, size = struct.unpack_from('<II', cmds, o)
        if c == LC:
            name = struct.unpack_from('16s', cmds, o + 8)[0].rstrip('\0')
            out.append((name,) + struct.unpack_from(is64 and '<QQQQ' or '<IIII', cmds, o + 24))
        o += size
    return out
def disk(path):
    f = open(path, 'rb').read()
    base = 0
    if f[:4] == '\xca\xfe\xba\xbe':
        want = is64 and 0x01000007 or 7
        for i in range(struct.unpack('>I', f[4:8])[0]):
            t, _, off, _, _ = struct.unpack_from('>IIIII', f, 8 + 20 * i)
            if t == want: base = off
    n, size = struct.unpack_from('<II', f, base + 16)
    return segs(f[base + HDR:base + HDR + size], n), HDR + size
bad = 0
for m in sys.argv[1:]:
    target, hunks = None, []
    for l in open(m):
        w = l.split()
        if w[:1] == ['target']: target = w[1]
        if w[:2] == ['hunk', arch]: hunks.append((int(w[2], 16), w[3].decode('hex'), w[4].decode('hex')))
    if not hunks: continue
    name = target.split('/')[-1]
    try: ctypes.CDLL(target)
    except OSError, e:
        print arch, name, 'NOT LOADED', e; bad = 1; continue
    h = None
    for i in range(d._dyld_image_count()):
        if d._dyld_get_image_name(i) == target: h = d._dyld_get_image_header(i)
    if h is None: print arch, name, 'NOT FOUND among the loaded images'; bad = 1; continue
    n, size = struct.unpack('<II', ctypes.string_at(h + 16, 8))
    mem = segs(ctypes.string_at(h + HDR, size), n)
    slide = h - [s for s in mem if s[0] == '__TEXT'][0][1]
    ds, hdrend = disk(target)
    c = dict(patched=0, stock=0, other=0, header=0)
    for off, exp, rep in hunks:
        if off < hdrend: c['header'] += 1; continue
        k = 'other'
        for s, _, _, fo, fs in ds:
            if fs and fo <= off < fo + fs:
                a = [x for x in mem if x[0] == s][0][1] + slide + off - fo
                got = ctypes.string_at(a, len(exp))
                k = got == rep and 'patched' or got == exp and 'stock' or 'other'
        c[k] += 1
    region = is64 and 0x7fff80000000 <= h < 0x7fffc0000000 or not is64 and 0x90000000 <= h < 0xb0000000
    print arch, name, region and "cache-range" or "outside-range", 'patched=%(patched)d stock=%(stock)d other=%(other)d header=%(header)d' % c
sys.exit(bad)
