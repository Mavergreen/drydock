#!/bin/sh
# platform: host-agnostic -- writes files with Python 2.7 or 3; no compiler, and nothing written is ever run
#   usage: make-app.sh DIR KIND...
#          Writes DIR/KIND/Sample.app for each KIND, a row of the table below. KIND "all" is every row, "list" prints
#          their names and writes nothing, and "huge", which "all" leaves out, has 100,000 files.
set -eu
[ $# -ge 2 ] || { echo 'usage: make-app.sh DIR KIND...' >&2; exit 2; }
LIB=$(cd "$(dirname "$0")/../lib" && pwd)
PY=$(command -v python3) || PY=$(command -v python) || { echo 'make-app.sh: no python3 or python' >&2; exit 1; }
export LIB
exec "$PY" - "$@" <<'PY'
import io, json, os, struct, sys, zipfile
sys.dont_write_bytecode = True
sys.path[0] = os.environ['LIB']
from asar import asar

# Names are bytes, so that one spelled in NFD stays so.
fs = getattr(os, 'fsencode', lambda s: s)
NFC, NFD, OHM = b'caf\xc3\xa9', b'cafe\xcc\x81', b'\xe2\x84\xa6'
X64, ARM64 = 0x01000007, 0x0100000c

def macho(cpu=X64, text=b''):
    return struct.pack('<IIIIIIII', 0xfeedfacf, cpu, 3 if cpu == X64 else 0, 6, 0, 0, 0, 0) + text

def fat(*images):
    head, body, at = struct.pack('>II', 0xcafebabe, len(images)), b'', 4096
    for cpu, data in images:
        head += struct.pack('>IIIII', cpu, 3 if cpu == X64 else 0, at, len(data), 12)
        data += b'\0' * (-len(data) % 4096)
        body += data
        at += len(data)
    return head + b'\0' * (4096 - len(head)) + body

def zipped(*names, **kw):
    b, what = io.BytesIO(), kw.get('what', b'x\n')
    with zipfile.ZipFile(b, 'w') as z:
        for n in names:
            z.writestr(zipfile.ZipInfo(n, (1980, 1, 1, 0, 0, 0)), what)
    return b.getvalue()

class Link:
    def __init__(self, text): self.text = text
class Unpacked:     # an ASAR's entry whose file isn't in it
    def __init__(self, size): self.size = size
DIR = None

def text(name):
    return json.dumps(name.decode('utf-8'))

def pack(*entries):
    """An ASAR of (path, bytes, Link, Unpacked or DIR) in this order; a directory is made where one is needed. A path
    twice is two entries."""
    root, data = [], [b'']
    folders = {b'': root}
    def folder(path):
        if path not in folders:
            up, _, name = path.rpartition(b'/')
            folders[path] = []
            folder(up).append((name, folders[path]))
        return folders[path]
    def place(path):
        up, _, name = path.rpartition(b'/')
        return folder(up), name
    for path, what in entries:
        at, name = place(path)
        if what is DIR: at.append((name, []))
        elif isinstance(what, Link): at.append((name, '{"link":%s}' % text(what.text)))
        elif isinstance(what, Unpacked): at.append((name, '{"size":%d,"unpacked":true}' % what.size))
        else:
            at.append((name, '{"size":%d,"offset":"%d"}' % (len(what), len(data[0]))))
            data[0] += what
    def index(at):
        return '{"files":{%s}}' % ','.join('%s:%s' % (text(n), index(v) if isinstance(v, list) else v) for n, v in at)
    return asar(None, data[0], raw_json=index(root))

def package(**keys):
    return json.dumps(dict({'name': 'sample', 'main': 'main.js'}, **keys)).encode()

JS = b'"use strict"\n'
def code(*more, **keys):
    """The entries of a payload that starts, and MORE."""
    return ((b'package.json', package(**keys)), (b'main.js', JS)) + more

def tree(prefix, entries):
    return dict((prefix + b'/' + path, what) for path, what in entries)

def plus(files, *more):
    files.update(more)
    return files

SENTINEL = b'dL7pKGdnNz796PbbjQWNKmHXBZaB9tsX'

def framework(electron, chrome, node, fuses):
    s = b'\0Chrome/%s Electron/%s\0'
    if electron: s += ('Chrome/%s Electron/%s' % (chrome, electron)).encode() + b'\0'
    for n in [node] if node else []:
        s += ('https://nodejs.org/download/release/v%s/node-v%s-headers.tar.gz' % (n, n)).encode() + b'\0'
    if fuses is not None: s += SENTINEL + struct.pack('BB', 1, len(fuses)) + fuses.encode()
    return s

def plist(keys):
    def value(v):
        if isinstance(v, dict): return '<dict>%s</dict>' % ''.join('<key>%s</key>%s' % (k, value(v[k])) for k in sorted(v))
        return '<string>%s</string>' % v
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0">%s</plist>\n' % value(keys)).encode('utf-8')

RES, FW = b'Contents/Resources', b'Contents/Frameworks/Electron Framework.framework'

def app(files=None, info=None, electron='44.12.2', chrome='150.0.7871.216', node='24.23.0', fuses='000000000',
        exe='Sample', slices=(X64,), **res):
    """An app that has nothing to say about it but its JavaScript, and what differs from that."""
    keys = {'CFBundleIdentifier': 'org.example.sample', 'CFBundleShortVersionString': '1.2.3',
            'CFBundleExecutable': exe, 'LSMinimumSystemVersion': '10.9.0'}
    keys.update(info or {})
    keys = dict((k, v) for k, v in keys.items() if v is not None)
    s = framework(electron, chrome, node, fuses)
    images = [(cpu, macho(cpu, s)) for cpu in slices]
    f = {
        b'Contents/Info.plist': plist(keys),
        b'Contents/MacOS/' + exe.encode('utf-8'): macho(),
        FW + b'/Versions/A/Electron Framework': images[0][1] if len(images) == 1 else fat(*images),
        FW + b'/Versions/A/Resources/Info.plist': plist({'CFBundleVersion': electron or '44.12.2'}),
        FW + b'/Versions/A/Resources/framework.js': JS,
        FW + b'/Versions/Current': Link(b'A'),
        FW + b'/Electron Framework': Link(b'Versions/Current/Electron Framework'),
        FW + b'/Resources': Link(b'Versions/Current/Resources'),
        b'Contents/Frameworks/Sample Helper (GPU).app/Contents/MacOS/Sample Helper (GPU)': macho(),
        b'Contents/Frameworks/Squirrel.framework/Squirrel': macho(),
    }
    f.update((RES + b'/' + k.encode().replace(b'__', b'-').replace(b'_', b'.'), v) for k, v in res.items())
    f.update(files or {})
    return dict((k, v) for k, v in f.items() if v is not None)

def dirs(electron, app_entries=code(), asar_entries=code(), **kw):
    """Both payloads, app and app.asar."""
    return app(tree(RES + b'/app', app_entries), electron=electron, app_asar=pack(*asar_entries), **kw)

def main_in_dir(entries, **kw):
    return app(tree(RES + b'/app', entries), **kw)

def universal(sep, **more):
    side = lambda n: {RES + b'/app-' + n + b'.asar': pack(*code())} if sep == 'asar' else tree(RES + b'/app-' + n, code())
    f = side(b'x64')
    f.update(side(b'arm64'))
    f.update(more.pop('files', {}))
    return app(f, app_asar=pack((b'package.json', package(main='index.js')), (b'index.js', JS)), slices=(X64, ARM64), **more)

U = RES + b'/app.asar.unpacked/'
NATIVE = macho(text=b'native')
PLAIN = pack(*code())
FOUR14 = dict(electron='14.2.9', node='14.17.0', fuses='00')
FIFTEEN = dict(node='16.5.0', fuses='000000')
ON = '000001000'     # only_load_app_from_asar

def parent_step(target, *more):
    entries = ((b'lib/sub/x', JS), (b'lib/main.js', b'other')) + more
    files = tree(U[:-1], ((b'main.js', JS), (b'l', Link(target))) + entries)
    return app(files, app_asar=pack(*code((b'l', Link(b'main.js')), *entries)))

KINDS = {
    'plain': lambda: app(app_asar=PLAIN),
    # versions and fuses
    'no-pair': lambda: app(app_asar=PLAIN, electron=None),
    'no-node': lambda: app(app_asar=PLAIN, node=None),
    'no-fuses': lambda: app(app_asar=PLAIN, fuses=None),
    'no-framework-file': lambda: app({FW + b'/Versions/A/Electron Framework': None}, app_asar=PLAIN),
    'release': lambda: app(app_asar=PLAIN, electron='44.12.1'),
    'node-major': lambda: app(app_asar=PLAIN, node='22.11.0'),
    'node-minor': lambda: app(app_asar=PLAIN, node='24.25.0'),
    'node-floor': lambda: app(app_asar=PLAIN, node='24.24.9'),
    'fuses-set': lambda: app(app_asar=PLAIN, fuses='10r000001'),
    # Info.plist
    'id-none': lambda: app(info={'CFBundleIdentifier': None}, app_asar=PLAIN),
    'id-bad': lambda: app(info={'CFBundleIdentifier': 'org.example.my app'}, app_asar=PLAIN),
    'id-dots': lambda: app(info={'CFBundleIdentifier': 'org..sample'}, app_asar=PLAIN),
    'no-plist': lambda: app({b'Contents/Info.plist': None}, app_asar=PLAIN),
    'bad-plist': lambda: app({b'Contents/Info.plist': b'<plist><dict><key>'}, app_asar=PLAIN),
    'no-exe-key': lambda: app(info={'CFBundleExecutable': None}, app_asar=PLAIN),
    'exe-outside': lambda: app(info={'CFBundleExecutable': '../Resources/x'}, app_asar=PLAIN),
    'no-version-key': lambda: app(info={'CFBundleShortVersionString': None}, app_asar=PLAIN),
    'min-11': lambda: app(info={'LSMinimumSystemVersion': '11.0'}, app_asar=PLAIN),
    'min-10.9.5': lambda: app(info={'LSMinimumSystemVersion': '10.9.5'}, app_asar=PLAIN),
    'min-10.9.6': lambda: app(info={'LSMinimumSystemVersion': '10.9.6'}, app_asar=PLAIN),
    'min-arch': lambda: app(info={'LSMinimumSystemVersionByArchitecture': {'x86_64': '12.0'}}, app_asar=PLAIN),
    'min-odd': lambda: app(info={'LSMinimumSystemVersion': 'eleven'}, app_asar=PLAIN),
    'min-arm': lambda: app(info={'LSMinimumSystemVersionByArchitecture': {'arm64': '12.0'}}, app_asar=PLAIN),
    # which payload
    'both-14': lambda: dirs(**FOUR14),
    'both-15': lambda: dirs('15.0.0', **FIFTEEN),
    'both-15-beta': lambda: dirs('15.0.0-beta.1', **FIFTEEN),
    'both-unknown': lambda: dirs(None),
    'both-no-fuses': lambda: dirs('44.12.2', fuses=None),
    'dir-no-pair': lambda: main_in_dir(code(), electron=None),
    'dir': lambda: main_in_dir(code()),
    'fuse-dir': lambda: main_in_dir(code(), fuses=ON),
    'fuse-both': lambda: dirs('44.12.2', fuses=ON),
    'none': lambda: app(),
    'default-only': lambda: app({RES + b'/default_app.asar': PLAIN}),
    'arm-only': lambda: app(app__arm64_asar=PLAIN),
    'passed-over': lambda: dirs('44.12.2', asar_entries=((b'package.json', b'{"main": '), (b'index.js', JS))),
    'passed-over-14': lambda: dirs(app_entries=((b'package.json', b'{"main": '), (b'index.js', JS)), **FOUR14),
    'no-package': lambda: dirs('44.12.2', asar_entries=((b'index.js', JS),)),
    'odd-package': lambda: app(app_asar=pack((b'package.json', b'{"main": "\\ud800.js"}'), (b'index.js', JS))),
    'array-package': lambda: app(app_asar=pack((b'package.json', b'[]'), (b'index.js', JS))),
    'array-package-45': lambda: app(electron='45.0.0', node='24.24.0', app_asar=pack((b'package.json', b'[]'), (b'index.js', JS))),
    'large-package': lambda: app(app_asar=pack((b'package.json', package() + b' ' * (4 << 20)), (b'main.js', JS))),
    'bom': lambda: app(app_asar=pack((b'package.json', b'\xef\xbb\xbf' + package()), (b'main.js', JS))),
    'bad-asar': lambda: app(app_asar=asar(None, b'', raw_json='{"files": 1}')),
    'asar-dir': lambda: app(tree(RES + b'/app.asar', code())),
    'asar-dir-fuse': lambda: app(tree(RES + b'/app.asar', code()), fuses=ON),
    'asar-dir-fuse-28.2': lambda: app(tree(RES + b'/app.asar', code()), electron='28.2.0', node='18.18.2', fuses='0000010'),
    'no-resources': lambda: dict((k, v) for k, v in app().items() if not k.startswith(RES)),
    'other-archive': lambda: app({RES + b'/APP-legacy.asar.unpacked/x': b'x'}, app_asar=PLAIN, app__legacy_asar=pack((b'old.js', JS))),
    'linked-dir': lambda: app(plus(tree(RES + b'/code', code()), (RES + b'/app', Link(b'code')))),
    # universal
    'universal-asar': lambda: universal('asar'),
    'universal-dir': lambda: universal('dir'),
    'universal-both': lambda: universal('asar', files=tree(RES + b'/app-x64', code())),
    'universal-taken': lambda: universal('asar', files={RES + b'/app/readme.txt': b'x\n'}),
    'universal-fallback': lambda: universal('asar', files={RES + b'/app-x64.asar': pack(*code((b'index.js', JS), main='gone'))}),
    # the main script
    'main-number': lambda: app(app_asar=pack(*code((b'index.js', JS), main=5))),
    'main-zero': lambda: app(app_asar=pack(*code((b'index.js', JS), main=0))),
    'main-number-45': lambda: app(electron='45.0.0', node='24.24.0', app_asar=pack(*code((b'index.js', JS), main=5))),
    'main-empty': lambda: app(app_asar=pack(*code((b'index.js', JS), main=''))),
    'main-null': lambda: app(app_asar=pack(*code((b'index.js', JS), main=None))),
    'main-absent': lambda: app(app_asar=pack((b'package.json', b'{}'), (b'index.js', JS))),
    'main-bare': lambda: app(app_asar=pack((b'package.json', package(main='start')), (b'start', JS))),
    'main-outside': lambda: app(app_asar=pack(*code(main='../x'))),
    'main-dots': lambda: app(app_asar=pack(*code(main='./lib/../main.js'))),
    'main-slash': lambda: app(app_asar=pack(*code(main='/main.js'))),
    'main-no-ext': lambda: app(app_asar=pack(*code(main='main'))),
    'main-lib': lambda: app(app_asar=pack(*code((b'lib/index.js', JS), main='lib'))),
    'main-lib-package': lambda: app(app_asar=pack(*code((b'lib/package.json', package(main='go')), (b'lib/go.js', JS), main='lib/'))),
    'main-lib-before': lambda: app(app_asar=pack(*code((b'lib/index.js', JS), (b'lib.js', JS), main='lib'))),
    'main-lib-slash': lambda: app(app_asar=pack(*code((b'lib/index.js', JS), (b'lib.js', JS), main='lib/'))),
    'main-json': lambda: app(app_asar=pack(*code((b'a.node', NATIVE), (b'a.json', b'{}'), main='a'))),
    'main-node': lambda: app(app_asar=pack(*code((b'a.node', NATIVE), main='a'))),
    'main-gone': lambda: app(app_asar=pack(*code(main='gone.js'))),
    'main-module': lambda: app(app_asar=pack(*code(type='module'))),
    'main-module-no-ext': lambda: app(app_asar=pack(*code(type='module', main='main'))),
    'main-long': lambda: app(app_asar=pack(*code(main=u'a' * 299 + u'\u00e9'))),
    'main-mjs': lambda: app(app_asar=pack(*code((b'a.mjs', JS), main='a.mjs'))),
    'main-cjs': lambda: app(app_asar=pack(*code((b'a.cjs', JS), main='a.cjs', type='module'))),
    'main-case-dir': lambda: main_in_dir(code(main='Main.js')),
    'main-case-asar': lambda: app(app_asar=pack(*code(main='Main.js'))),
    'main-link': lambda: app(app_asar=pack(*code((b'go', Link(b'lib')), (b'lib/a.js', JS), main='go/a.js'))),
    'main-link-chain': lambda: app(app_asar=pack(*code((b'go', Link(b'via/x')), (b'via', Link(b'lib')), (b'lib/x/a.js', JS), main='go/a.js'))),
    'main-link-nfd': lambda: app(app_asar=pack(*code((b'go', Link(NFD)), (NFD + b'/a.js', JS), main='go/a.js'))),
    'main-link-nfd-mismatch': lambda: app(app_asar=pack(*code((b'go', Link(NFD)), (NFC + b'/a.js', JS), main='go/a.js'))),
    'main-link-loop': lambda: app(app_asar=pack(*code((b'a', Link(b'b/x')), (b'b', Link(b'a/x')), main='a/m.js'))),
    'main-unpacked-missing': lambda: app(app_asar=pack((b'package.json', package()), (b'main.js', Unpacked(9)))),
    'main-lib-out': lambda: app(app_asar=pack(*code((b'lib/package.json', package(main='../../x')), main='lib'))),
    'main-lib-fallback': lambda: app(app_asar=pack(*code((b'lib/package.json', package(main='gone')), (b'lib/index.js', JS), main='lib'))),
    'main-link-out': lambda: app(plus(tree(RES + b'/app', code((b'go.js', Link(b'../out.js')), main='go.js')),
                                      (RES + b'/out.js', JS))),
    'main-link-away': lambda: main_in_dir(code((b'go.js', Link(b'/away.js')), main='go.js')),
    'main-in-broken': lambda: main_in_dir(code((b'x.asar', asar(None, b'', raw_json='{"files": 1}')), main='x.asar/a.js')),
    'main-nfd': lambda: main_in_dir(code((NFD + b'/' + NFD + b'.js', JS), main=(NFC + b'/' + NFC + b'.js').decode('utf-8'))),
    'main-nfd-asar': lambda: app(app_asar=pack(*code((NFD + b'.js', JS), main=(NFC + b'.js').decode('utf-8')))),
    'main-ohm': lambda: main_in_dir(code((OHM + b'/a.js', JS), main=(OHM + b'/a.js').decode('utf-8'))),
    'other-ohm': lambda: main_in_dir(code((OHM + b'/a.js', JS))),
    'exe-ohm': lambda: app(app_asar=PLAIN, exe=OHM.decode('utf-8')),
    'ohm-twice': lambda: app(plus(tree(b'Contents/' + OHM + b'/app', code()), (b'Contents/' + OHM + b'/MacOS/Sample', macho()),
                                  (b'Contents/MacOS/Sample', None), (b'Contents/MacOS', Link(OHM + b'/MacOS')),
                                  (RES + b'/app', Link(b'../' + OHM + b'/app')))),
    # app.asar.unpacked
    'unpacked': lambda: app({U + b'lib/n.node': NATIVE}, app_asar=pack(*code((b'lib/n.node', Unpacked(len(NATIVE)))))),
    'unpacked-case': lambda: app({U + b'LIB/' + NFD + b'.node': NATIVE},
                                 app_asar=pack(*code((b'lib/' + NFC + b'.node', Unpacked(len(NATIVE)))))),
    'unpacked-missing': lambda: app(app_asar=pack(*code((b'lib/n.node', Unpacked(9))))),
    'unpacked-unlisted': lambda: app({U + b'lib/n.node': NATIVE, U + b'more/x': b'x', U + b'more/l': Link(b'x')},
                                     app_asar=pack(*code((b'lib/n.node', Unpacked(len(NATIVE)))))),
    'unpacked-same': lambda: app({U + b'main.js': JS}, app_asar=PLAIN),
    'unpacked-differs': lambda: app({U + b'main.js': JS.upper()}, app_asar=PLAIN),
    'unpacked-kind': lambda: app({U + b'main.js/x': JS, U + b'lib': JS}, app_asar=pack(*code((b'lib/a.js', JS)))),
    'unpacked-link': lambda: app({U + b'l': Link(b'main.js'), U + b'main.js': JS},
                                 app_asar=pack(*code((b'l', Link(b'main.js'))))),
    'unpacked-link-differs': lambda: app({U + b'l': Link(b'main.js'), U + b'main.js': JS},
                                         app_asar=pack(*code((b'l', Link(b'package.json'))))),
    'unpacked-link-dangling': lambda: app({U + b'l': Link(b'GONE')}, app_asar=pack(*code((b'l', Link(b'gone'))))),
    'unpacked-link-dangling-other': lambda: app({U + b'l': Link(b'other')}, app_asar=pack(*code((b'l', Link(b'gone'))))),
    'unpacked-link-chain': lambda: app({U + b'l': Link(b'mid'), U + b'mid': Link(b'main.js'), U + b'main.js': JS},
                                       app_asar=pack(*code((b'l', Link(b'mid')), (b'mid', Link(b'main.js'))))),
    'unpacked-link-away': lambda: app({U + b'l': Link(b'/elsewhere')}, app_asar=pack(*code((b'l', Link(b'gone'))))),
    'unpacked-root-file': lambda: app({U[:-1]: b'x'}, app_asar=PLAIN),
    'unpacked-root-link': lambda: app({U[:-1]: Link(b'files'), RES + b'/files/x': b'x'}, app_asar=PLAIN),
    'unpacked-link-parent': lambda: app({U + b'sub/l': Link(b'../main.js'), U + b'main.js': JS},
                                        app_asar=pack(*code((b'sub/l', Link(b'main.js'))))),
    'unpacked-link-parent-dir': lambda: parent_step(b'lib/sub/../../main.js'),
    'unpacked-link-parent-file': lambda: parent_step(b'via/../main.js', (b'via', JS)),
    'unpacked-link-parent-link': lambda: parent_step(b'via/../main.js', (b'via', Link(b'lib/sub'))),
    'unpacked-link-parent-missing': lambda: parent_step(b'via/../main.js'),
    'unpacked-link-parent-nested': lambda: parent_step(b'lib/.././via//../main.js', (b'via', Link(b'lib/sub'))),
    'unpacked-link-same-end': lambda: app({U + b'l': Link(b'main.js'), U + b'mid': Link(b'main.js'), U + b'main.js': JS},
                                          app_asar=pack(*code((b'l', Link(b'mid')), (b'mid', Link(b'main.js'))))),
    'unpacked-link-file': lambda: app({U + b'l': JS}, app_asar=pack(*code((b'l', Link(b'main.js'))))),
    'unpacked-behind-link': lambda: app({U + b'n.node': Link(b'real'), U + b'real': NATIVE},
                                        app_asar=pack(*code((b'n.node', Unpacked(len(NATIVE))), (b'real', NATIVE)))),
    'unpacked-behind-case-link': lambda: app({U + b'N.node': Link(b'real'), U + b'real': NATIVE},
                                             app_asar=pack(*code((b'n.node', Unpacked(len(NATIVE))), (b'real', NATIVE)))),
    'unpacked-asar': lambda: app({U + b'in.asar': PLAIN}, app_asar=pack(*code((b'in.asar', Unpacked(len(PLAIN)))))),
    'unpacked-other': lambda: app({RES + b'/data.asar.unpacked/extra': b'x'}, app_asar=PLAIN, data_asar=pack((b'a', b'a'))),
    # names
    'collide': lambda: app(app_asar=pack(*code((b'lib/a.js', JS), (b'lib/A.js', JS), (b'lib/b.js', JS)))),
    'collide-form': lambda: app(app_asar=pack(*code((NFC, b'1'), (NFD, b'2')))),
    'collide-three': lambda: app(app_asar=pack(*code((b'x', b'1'), (b'X', DIR), (b'x', b'2')))),
    'collide-removed': lambda: app(app_asar=PLAIN, app__arm64_asar=pack((b'a', b'1'), (b'A', b'2'))),
    'bang': lambda: main_in_dir(code((b'a!b/c!!.js', JS), (b'!d.js', JS), main='a!b/c!!.js')),
    'bang-asar': lambda: app(app_asar=pack(*code((b'a!b/c!!.js', JS), (b'!d.js', JS), (b'l', Link(b'!d.js')), main='a!b/c!!'))),
    'control': lambda: app(app_asar=pack(*code((b'a\tb\x1b[1m', b'1'), (b'A\tb\x1b[1m', b'2')))),
    'collide-kelvin': lambda: main_in_dir(code((b'\xe2\x84\xaa', b'1'), (b'k', b'2'))),
    'arm-beside': lambda: main_in_dir(code(), app__arm64_asar=PLAIN),
    # what can't be read
    'dangling': lambda: app({RES + b'/lost': Link(b'nowhere')}, app_asar=PLAIN),
    'cut-macho': lambda: app({RES + b'/cut': b'\xcf\xfa\xed\xfe'}, app_asar=PLAIN),
    'cut-macho-removed': lambda: app({FW + b'/Versions/A/cut': b'\xcf\xfa\xed\xfe'}, app_asar=PLAIN),
    'dots': lambda: app(app_asar=pack(*code((b'../x', b'1')))),
    # the rest
    'update-yml': lambda: app({RES + b'/app-update.yml': b'x: y\n'}, app_asar=PLAIN),
    'update-wrong-place': lambda: app(app_asar=pack(*code((b'app-update.yml', b'x'), (b'electron-updater/main.js', JS)))),
    'updater': lambda: app(app_asar=pack(*code((b'node_modules/electron-updater/out/main.js', JS)))),
    'archives': lambda: app({RES + b'/a.jar': zipped('a', 'b', 'c'), RES + b'/broken.zip': zipped('a', 'b')[:-8]},
                            app_asar=pack(*code((b'z.zip', zipped('a.js', 'b.node'))))),
    'archive-fat': lambda: app({RES + b'/a.jar': zipped('n', what=fat((X64, macho()), (ARM64, macho(ARM64))))}, app_asar=PLAIN),
    'scripts': lambda: app({RES + b'/cli': b'#!/usr/bin/env node\n', RES + b'/run': b'#!/bin/sh\necho node\n',
                            RES + b'/nodes': b'#!/usr/bin/nodes\n'},
                           app_asar=pack(*code((b'a.mjs', JS), (b'b.cjs', JS), (b'c.json', b'{}'), (b'd.ts', JS)))),
    'converted': lambda: app({FW + b'/x': None, RES + b'/drydock-electron/receipt.json': b'{}'}, app_asar=PLAIN),
    'not-electron': lambda: dict((k, v) for k, v in app().items() if not k.startswith(FW)),
}

def huge():
    # The first 65,536 names are one name to a Mac, the others are listed as files beside the archive and aren't there.
    one = [bytes(bytearray(c - 32 * (i >> k & 1) for k, c in enumerate(bytearray(b'abcdefghijklmnop')))) for i in range(1 << 16)]
    rest = [(('d%d/f%d.node' % (i // 1000, i)).encode(), Unpacked(9)) for i in range(100000 - len(one))]
    return app(app_asar=pack(*code(*([(n, b'') for n in one] + rest))))

def write(top, files):
    for path in sorted(files):
        what, full = files[path], os.path.join(top, path)
        if not os.path.isdir(os.path.dirname(full)): os.makedirs(os.path.dirname(full))
        if isinstance(what, Link): os.symlink(what.text, full)
        else:
            with open(full, 'wb') as f: f.write(what)

out, kinds = fs(sys.argv[1]), sys.argv[2:]
if kinds == ['list']:
    print('\n'.join(sorted(KINDS)))
    sys.exit(0)
for kind in sorted(KINDS) if kinds == ['all'] else kinds:
    if kind not in KINDS and kind != 'huge': sys.exit('make-app.sh: no kind ' + kind)
    write(os.path.join(out, fs(kind), b'Sample.app'), huge() if kind == 'huge' else KINDS[kind]())
PY
