# platform: host-agnostic -- Python 3 standard library on macOS and Linux.
"""End-to-end read-only checks using generated, non-Apple fixtures."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from test_d2_cache import make_cache
from test_d2_files import fixture
from test_d2_signature import signed_cache
import d2_report

TOOL = Path(__file__).resolve().parents[1] / 'tools' / 'd2_report.py'
PATHS = ['/usr/lib/libxml2.2.dylib', '/usr/lib/libicucore.A.dylib',
         '/usr/lib/libxslt.1.dylib',
         '/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation',
         '/usr/lib/libarchive.2.dylib']
ARCHES = ('x86_64', 'i386')


def sha(data):
    return hashlib.sha256(data).hexdigest()


class ReportTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.record = {'build': '13F1911', 'generation': 'fixture-A',
                       'provenance': 'test', 'files': [], 'caches': {}}
        self.populate('original')

    def put(self, name, data):
        dest = self.root / name.lstrip('/')
        dest.parent.mkdir(exist_ok=True, parents=True)
        dest.write_bytes(data)

    def populate(self, state, start=4096, missing=False):
        self.record['files'] = []
        for path in PATHS:
            old, new, manifest = fixture(path)
            self.put(path, old if state == 'original' else new)
            self.put('manifests/' + Path(path).name + '.dpatch', manifest)
            self.record['files'].append(dict(path=path, manifest=sha(manifest)))
        for arch in ARCHES:
            buf = make_cache(arch, PATHS[1:] if missing else PATHS, start=start)
            images = {}
            for i, path in enumerate(PATHS):
                images[path] = {'uuid': format(i + 1, '032x'), 'offsets': {'256': 512}}
                if not missing:
                    pos = start + 4096 * i + 512
                    buf[pos:pos + 2] = bytes.fromhex('1122' if state == 'original' else '3344')
            data = signed_cache(buf)
            self.put('var/db/dyld/dyld_shared_cache_' + arch, data)
            self.record['caches'][arch] = dict(sha256=sha(data), images=images,
                                               trust='approved', authenticity='approved')

    def check(self, code=1, state='original', **kw):
        record = self.root / 'record.json'
        record.write_text(json.dumps(self.record))
        def snapshot():
            evidence = {}
            for p in self.root.rglob('*'):
                st = p.lstat()
                attrs = {}
                if hasattr(os, 'listxattr') and not p.is_symlink():
                    attrs = {k: os.getxattr(p, k) for k in os.listxattr(p)}
                evidence[p] = (st.st_mode, st.st_uid, st.st_gid, st.st_mtime_ns,
                               st.st_ctime_ns, getattr(st, 'st_flags', None), attrs,
                               sha(p.read_bytes()) if p.is_file() else None)
            return evidence
        before = snapshot()
        cmd = [sys.executable, '-B', str(TOOL), '--root', str(kw.get('root', self.root)),
               '--record', str(record), '--record-sha256', kw.get('pin', sha(record.read_bytes())),
               '--manifests', str(self.root / 'manifests'), '--expect', state]
        if kw.get("safari"):
            cmd.append("--safari")
        proc = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(snapshot(), before)
        self.assertEqual(proc.returncode, code, proc.stderr + proc.stdout[:1000])
        result = json.loads(proc.stdout)
        self.assertEqual(result['passed'], code == 0, proc.stdout[:2000])
        return result

    def test_without_dir_fd(self):
        real_open = os.open

        def legacy_open(*args, **kwargs):
            if 'dir_fd' in kwargs:
                raise NotImplementedError('dir_fd unavailable on this platform')
            return real_open(*args, **kwargs)

        cwd = Path.cwd()
        path = self.root / PATHS[0][1:]
        with patch.object(os, 'open', legacy_open):
            self.assertEqual(d2_report.read(self.root, PATHS[0]), path.read_bytes())
            self.assertEqual(Path.cwd(), cwd)
            with self.assertRaises(FileNotFoundError):
                d2_report.read(self.root, 'usr/lib/missing')
            self.assertEqual(Path.cwd(), cwd)
            original = path.rename(self.root / 'other')
            path.symlink_to(original)
            with self.assertRaises(OSError):
                d2_report.read(self.root, PATHS[0])
            self.assertEqual(Path.cwd(), cwd)
            path.unlink()
            original.rename(path)
            directory = path.parent
            moved = directory.rename(self.root / 'elsewhere')
            directory.symlink_to(moved)
            with self.assertRaises(OSError):
                d2_report.read(self.root, PATHS[0])
            self.assertEqual(Path.cwd(), cwd)

    def test_layouts(self):
        for state, start in [('original', 4096), ('patched', 8192)]:
            self.populate(state, start)
            report = self.check(0, state)
            self.assertEqual(report['runtime'], 'pending')
            self.assertEqual(len(report['files']), 5)
            for arch in ARCHES:
                self.assertEqual(len(report['caches'][arch]['images']), 5)
                self.assertEqual(report['caches'][arch]['images'][PATHS[0]]['state'], state)
            self.assertEqual(report['safari']['state'], 'unsupported')

    def test_untrusted(self):
        self.check(pin='0' * 64)
        self.check(root='/')
        self.check(state='patched')
        self.record['build'] = 'unknown'
        self.check()

    def test_missing_image(self):
        self.populate('original', missing=True)
        self.assertEqual(self.check()['caches']['i386']['images'][PATHS[0]]['state'], 'absent')

    def test_mapping(self):
        ref = self.record['caches']['x86_64']['images'][PATHS[0]]
        ref['offsets'] = {}
        self.check()
        ref['offsets'] = {'256': 520}
        self.check()
        ref.update(uuid='0' * 32, offsets={'256': 512})
        self.check()

    def test_generation(self):
        item = self.record['caches']['i386']
        item['trust'] = 'unknown'
        self.check()
        item.update(trust='approved', sha256='0' * 64)
        self.check()

    def test_coverage(self):
        self.record['files'].pop()
        self.check()

    def test_symlink(self):
        path = self.root / PATHS[0][1:]
        other = path.rename(self.root / 'other')
        path.symlink_to(other)
        self.check()

    def test_safari(self):
        import plistlib
        fw = "System/Library/PrivateFrameworks/Safari.framework/Versions/A/"
        data = bytes.fromhex("cffaedfe07000001") + bytes(32)
        self.put(fw + "Safari", data)
        self.put(fw + "Resources/Info.plist", plistlib.dumps({"CFBundleVersion": "fixture"}))
        safari = self.check(safari=True)["safari"]
        self.assertEqual(safari["state"], "unsupported")
        self.assertEqual(safari["version"], "fixture")
        self.assertEqual(safari["sha256"], sha(data))
        self.assertEqual(safari["arch"], "x86_64")

    def test_page_damage(self):
        name = 'var/db/dyld/dyld_shared_cache_x86_64'
        buf = bytearray((self.root / name).read_bytes())
        buf[4608] ^= 1
        self.put(name, buf)
        cache = self.check()['caches']['x86_64']
        self.assertIn('page hash', cache['reason'])
        self.assertEqual(cache['images'][PATHS[0]]['state'], 'unresolved')

    def test_missing_file(self):
        (self.root / PATHS[0][1:]).unlink()
        report = self.check()
        self.assertEqual(report['files'][PATHS[0]]['state'], 'absent')
        self.assertEqual(report['caches']['i386']['images'][PATHS[0]]['state'], 'original')

    def test_preserved_tree(self):
        (self.root / 'private').mkdir()
        (self.root / 'var').rename(self.root / 'private/var')
        (self.root / 'var').symlink_to('private/var')
        self.check(0)

    def test_subtypes(self):
        data = bytearray(fixture(PATHS[0])[0])
        data[15] = data[4104] = 8
        self.put(PATHS[0], data)
        self.assertIn('reason', self.check()['files'][PATHS[0]])

    def test_cache_subtype(self):
        buf = make_cache('x86_64', PATHS)
        buf[4104] = 8
        data = signed_cache(buf)
        self.put('var/db/dyld/dyld_shared_cache_x86_64', data)
        self.record['caches']['x86_64']['sha256'] = sha(data)
        self.assertIn('reason', self.check()['caches']['x86_64']['images'][PATHS[0]])

    def test_multiple_ranges(self):
        path = PATHS[0]
        item = self.record['files'][0]
        manifest = fixture(path)[2] + (b'hunk x86_64 0x10 00 01\n'
                                       b'hunk x86_64 0x120 0000 1122\n')
        item['manifest'] = sha(manifest)
        self.put('manifests/' + Path(path).name + '.dpatch', manifest)
        offsets = self.record['caches']['x86_64']['images'][path]['offsets']
        offsets['288'] = 516
        self.check(0)
        offsets['288'] = 512
        cache = self.check()['caches']['x86_64']
        self.assertIn('overlapping', cache['images'][path]['reason'])
        offsets['288'] = 516
        buf = make_cache('x86_64', PATHS)
        for i in range(5):
            pos = 4096 * (i + 1) + 512
            buf[pos:pos+2] = b'\x11\x22'
        buf[4612:4614] = b'\x11\x22'
        data = signed_cache(buf)
        self.put('var/db/dyld/dyld_shared_cache_x86_64', data)
        self.record['caches']['x86_64']['sha256'] = sha(data)
        cache = self.check()['caches']['x86_64']
        self.assertEqual(cache['images'][path]['state'], 'mixed')

    def test_bad_plist(self):
        fw = "System/Library/PrivateFrameworks/Safari.framework/Versions/A/"
        self.put(fw + "Safari", b"unknown")
        self.put(fw + "Resources/Info.plist", b"<?xml version='1.0'?><plist>")
        self.assertEqual(self.check(safari=True)['safari']['version'], 'unknown')

    def test_duplicate_record_key(self):
        from d2_report import unique
        with self.assertRaises(ValueError):
            json.loads('{"generation":"a","generation":"b"}', object_pairs_hook=unique)
