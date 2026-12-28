# platform: host-agnostic -- Python 3 standard library on macOS and Linux.
"""Synthetic v1 cache layouts for offline tests."""

from pathlib import Path
from struct import pack_into, unpack_from
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from d2_cache import Cache


PATH = "/usr/lib/example.dylib"
UUID = "0" * 31 + "1"
VM = 0x10000000


def make_cache(arch, paths, start=4096, stride=4096):
    """One mapping with a page of metadata followed by synthetic dylibs."""
    wide = arch == "x86_64"
    data = bytearray(start + stride * len(paths))
    magic = b"dyld_v1  x86_64" if wide else b"dyld_v1    i386"
    pack_into("<16s4I", data, 0, magic, 128, 1, 256, len(paths))
    pack_into("<3Q2I", data, 128, VM, len(data), 0, 5, 5)
    names = 256 + 32 * len(paths)
    for i, path in enumerate(paths):
        name = path.encode() + b"\0"
        pos = start + i * stride
        pack_into("<3Q2I", data, 256 + 32*i, VM + pos, 0, 0, names, 0)
        data[names:names+len(name)] = name
        names += len(name)
        assert names <= start
        header, segment = (32, 72) if wide else (28, 56)
        ident = (24 + len(name) + 7) & ~7
        pack_into("<7I", data, pos, 0xfeedfacf if wide else 0xfeedface,
                  0x1000007 if wide else 7, 3, 6, 3, segment + 24 + ident, 0)
        cmd = pos + header
        fmt = "<II16s4Q4I" if wide else "<II16s8I"
        pack_into(fmt, data, cmd, 0x19 if wide else 1, segment, b"__TEXT",
                  VM + pos, stride, pos, stride, 5, 5, 0, 0)
        cmd += segment
        pack_into("<II16s", data, cmd, 0x1b, 24, (i+1).to_bytes(16, "big"))
        cmd += 24
        pack_into("<6I", data, cmd, 0xd, ident, 24, 0, 0, 0)
        data[cmd+24:cmd+24+len(name)] = name
    return data


class CacheTest(unittest.TestCase):
    def test_placements(self):
        for arch in ("x86_64", "i386"):
            for start in (4096, 12288):
                data = make_cache(arch, [PATH], start)
                cache = Cache(bytes(data), arch)
                self.assertEqual(cache.locate(PATH, UUID, 4090, 6), start + 4090)
                with self.assertRaises(KeyError):
                    cache.locate("/other", UUID, 512, 1)

    def invalid(self, data, arch="x86_64", uuid=UUID, offset=512, size=1):
        with self.assertRaises(ValueError):
            Cache(bytes(data), arch).locate(PATH, uuid, offset, size)

    def test_mavericks_text_file_offset(self):
        for arch, header, field in (("x86_64", 32, 40), ("i386", 28, 32)):
            data = make_cache(arch, [PATH], 12288)
            segment = 12288 + header
            pack_into("<I", data, segment + field, 0)
            cache = Cache(bytes(data), arch)
            self.assertEqual(cache.locate(PATH, UUID, 512, 2), 12288 + 512)
            self.invalid(data, arch, offset=4095, size=2)
            for name in (b"__DATA", b"__TEXT_extra"):
                pack_into("<16s", data, segment + 8, name)
                self.invalid(data, arch)

    def test_identity(self):
        data = make_cache("x86_64", [PATH])
        self.invalid(data, "i386")
        self.invalid(data, uuid="f"*32)
        self.invalid(data, uuid="F"*32)
        self.invalid(make_cache("x86_64", [PATH, PATH]))
        data[4096+128+24+1] = ord("x")  # LC_ID_DYLIB disagrees with index
        self.invalid(data)

    def test_ranges(self):
        data = make_cache("x86_64", [PATH, "/other"])
        for offset, size in ((-1, 1), (512, 0), (4095, 2), (4096, 1), (True, 1)):
            self.invalid(data, offset=offset, size=size)
        for length in (0, 31, 260, len(data)-1):
            self.invalid(data[:length])

    def test_corrupt_layout(self):
        for field, value in ((16, 16), (28, 0xffffffff), (280, 0xffffffff),
                             (4100, 7), (4096+36, 0), (4096+32+40, 1),
                             (4096+32+48, 512), (4096+104, 0)):
            with self.subTest(field=field):
                data = make_cache("x86_64", [PATH])
                pack_into("<I", data, field, value)
                self.invalid(data)

    def test_neighbor_header_inside_segment(self):
        data = make_cache("x86_64", [PATH, "/other"])
        pack_into("<Q", data, 288, VM + 4096 + 512)
        self.invalid(data)

    def test_split_mapping(self):
        data = make_cache("x86_64", [PATH])
        data.extend(bytes(4096))
        pack_into("<I", data, 20, 2)
        pack_into("<3Q2I", data, 160, VM + 16384, 4096, 8192, 3, 3)
        count, length = unpack_from("<II", data, 4096 + 16)
        pack_into("<II", data, 4096 + 16, count + 1, length + 72)
        pack_into("<II16s4Q4I", data, 4096 + 32 + length, 0x19, 72, b"__DATA",
                  VM + 16384, 4096, 8192, 128, 3, 3, 0, 0)
        cache = Cache(bytes(data), "x86_64")
        self.assertEqual(cache.locate(PATH, UUID, 12288 + 127, 1), 8192 + 127)
        self.invalid(data, offset=12288 + 128)

    def test_optimized_linkedit_is_not_an_observation_range(self):
        data = make_cache("x86_64", [PATH])
        data.extend(bytes(4096))
        pack_into("<I", data, 20, 2)
        pack_into("<3Q2I", data, 160, VM + 16384, 4096, 8192, 1, 1)
        count, length = unpack_from("<II", data, 4096 + 16)
        pack_into("<II", data, 4096 + 16, count + 1, length + 72)
        cmd = 4096 + 32 + length
        pack_into("<II16s4Q4I", data, cmd, 0x19, 72, b"__LINKEDIT",
                  VM + 16384, 8192, 8192, 8192, 1, 1, 0, 0)
        cache = Cache(bytes(data), "x86_64")
        self.assertEqual(cache.locate(PATH, UUID, 512, 2), 4608)
        self.invalid(data, offset=12288)
        self.invalid(data, offset=12288 + 4096)
        pack_into("<I", data, cmd + 60, 3)
        self.invalid(data)
        pack_into("<I", data, cmd + 60, 1)
        pack_into("<Q", data, cmd + 32, 12288)
        self.invalid(data)
        pack_into("<Q", data, cmd + 32, 8192)
        pack_into("<Q", data, cmd + 40, 8000)
        self.invalid(data)
        pack_into("<Q", data, cmd + 40, 8192)
        pack_into("<16s", data, cmd + 8, b"__DATA")
        self.invalid(data)

    def test_overlapping_mapping(self):
        for address, file_offset in ((VM, 8192), (VM + 8192, 4096)):
            data = make_cache("x86_64", [PATH])
            data.extend(bytes(4096))
            pack_into("<I", data, 20, 2)
            pack_into("<3Q2I", data, 160, address, 4096, file_offset, 5, 5)
            self.invalid(data)
