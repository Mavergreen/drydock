# platform: host-agnostic -- Python 3 standard library on macOS and Linux.
"""Read-only D2 file evidence on synthetic universal dylibs."""

import hashlib
from pathlib import Path
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from d2_files import inspect_file


def fat_image(size=4096):
    data = bytearray(3 * size)
    struct.pack_into(">II", data, 0, 0xcafebabe, 2)
    for index, (cpu, magic) in enumerate(((0x1000007, 0xfeedfacf), (7, 0xfeedface))):
        start = size * (index + 1)
        struct.pack_into(">5I", data, 8 + index * 20, cpu, 3, start, size, 12)
        struct.pack_into("<4I", data, start, magic, cpu, 3, 6)
    return data


def fixture(path):
    data = fat_image()
    for start in (4096, 8192):
        data[start + 256:start + 258] = bytes.fromhex("1122")
    original = bytes(data)
    for start in (4096, 8192):
        data[start + 256:start + 258] = bytes.fromhex("3344")
    patched = bytes(data)
    manifest = f"""format drydock-patch 1
target {path}
source synthetic test
base sha256 {hashlib.sha256(original).hexdigest()} 13F1911
result sha256 {hashlib.sha256(patched).hexdigest()}
signature removed
group fixture
hunk x86_64 0x100 1122 3344
hunk i386 0x100 1122 3344
"""
    return original, patched, manifest.encode()


class FileEvidence(unittest.TestCase):
    path = "/usr/lib/example.dylib"

    def setUp(self):
        self.original, self.patched, self.manifest = fixture(self.path)

    def test_actual_manifest_inventory_includes_headers(self):
        data = bytes(fat_image(2 ** 21))
        counts = {"CoreFoundation": 6, "libarchive.2.dylib": 21,
                  "libicucore.A.dylib": 6, "libxml2.2.dylib": 28,
                  "libxslt.1.dylib": 6}
        for name, count in counts.items():
            with self.subTest(name=name):
                manifest = (ROOT / "tests/patch/manifests" / (name + ".dpatch")).read_bytes()
                path = manifest.decode().split("target ")[1].splitlines()[0]
                report = inspect_file(data, manifest, path)
                self.assertEqual("unresolved", report["state"])
                self.assertEqual(count, len(report["hunks"]))
                self.assertEqual(["x86_64", "i386"], [
                    h["arch"] for h in report["hunks"] if h["offset"] < 28])

    def test_both_states(self):
        for state, data in (("original", self.original), ("patched", self.patched)):
            report = inspect_file(data, self.manifest, self.path)
            self.assertEqual(hashlib.sha256(data).hexdigest(), report["sha256"])
            self.assertEqual(state, report["state"])
            self.assertEqual([dict(arch=arch, offset=256, original="1122",
                                   patched="3344", state=state)
                              for arch in ("x86_64", "i386")], report["hunks"])

    def test_partial_and_unknown(self):
        mixed = self.original[:8192] + self.patched[8192:]
        report = inspect_file(mixed, self.manifest, self.path)
        self.assertEqual("mixed", report["state"])
        self.assertEqual(["original", "patched"], [h["state"] for h in report["hunks"]])
        unknown = self.original[:4352] + b"??" + self.original[4354:]
        report = inspect_file(unknown, self.manifest, self.path)
        self.assertEqual("unresolved", report["hunks"][0]["state"])
        self.assertEqual("unresolved", report["state"])

    def test_whole_digest_and_each_hunk_required(self):
        for data, manifest in ((self.original + b"!", self.manifest),
                               (self.original, self.manifest.replace(b"1122", b"2233"))):
            self.assertEqual("unresolved", inspect_file(data, manifest, self.path)["state"])

    def test_bad_slice_table_or_macho(self):
        for index in (0, 7, 11, 19, 23, 27, 31, 39, 4096, 4100, 8204):
            with self.subTest(index=index), self.assertRaises(ValueError):
                data = bytearray(self.original)
                data[index] ^= 1
                inspect_file(bytes(data), self.manifest, self.path)
        with self.assertRaises(ValueError):
            inspect_file(self.original[:40], self.manifest, self.path)

    def test_invalid_manifest(self):
        for old, new in ((b"example", b"other"), (b"format", b"unknown"),
                         (b"0x100", b"0xfff"), (b"1122", b"11"), (b"1122", b"AA22"),
                         (b"1122", b"3344"), (b"sha256", b"md5"), (b"group", b"#"),
                         (b"i386", b"x86_64"), (b"hunk i386", b"#"),
                         (b"signature", b"signature removed\nsignature"),
                         (b"group", b"group\nhunk i386 0xff 1111 2222\ngroup")):
            with self.subTest(old=old, new=new), self.assertRaises(ValueError):
                inspect_file(self.original, self.manifest.replace(old, new), self.path)
