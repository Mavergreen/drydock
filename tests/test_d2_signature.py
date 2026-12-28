# platform: host-agnostic -- Python 3 standard library on macOS and Linux.
"""Synthetic v1 cache fixtures. No private binaries or signing keys."""
import hashlib
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from d2_signature import verify_cache


PAGE = 4096
LIMIT = 3 * PAGE
CD = LIMIT + 20
VECTOR = CD + 48
VM = 0x7fff00000000


def signed_cache(data, scatter=b"", to_eof=False):
    """Build a synthetic SHA-1 CodeDirectory over a page-aligned fixture."""
    assert len(data) % PAGE == 0
    payload = bytearray(data)
    slots = len(payload) // PAGE
    ident = b"fixture\0"
    hashes = 48 + len(scatter) + len(ident)
    size = hashes + 20 * slots
    struct.pack_into("<QQ", payload, 40, len(payload), 0 if to_eof else 20 + size)
    envelope = struct.pack(">5I", 0xfade0cc0, 20 + size, 1, 0, 20)
    directory = struct.pack(">9I4BII", 0xfade0c02, size, 0x20100, 2, hashes,
                            hashes - len(ident), 0, slots, len(payload),
                            20, 1, 0, 12, 0, 48 if scatter else 0)
    pages = b"".join(hashlib.sha1(payload[i:i + PAGE]).digest()
                     for i in range(0, len(payload), PAGE))
    return bytes(payload) + envelope + directory + scatter + ident + pages


def fixture():
    data = bytearray(LIMIT)
    data[:16] = b"dyld_v1  x86_64\0"
    struct.pack_into("<II", data, 16, 128, 2)
    struct.pack_into("<QQQII", data, 128, VM, PAGE, 0, 5, 5)
    struct.pack_into("<QQQII", data, 160, VM + 5 * PAGE, PAGE * 2, PAGE, 3, 3)
    data[PAGE] = 1
    scatter = (struct.pack(">IIQQ", 1, 0, VM, 0)
               + struct.pack(">IIQQ", 2, 1, VM + 5 * PAGE, 0) + bytes(24))
    return signed_cache(data, scatter)


class SignatureTests(unittest.TestCase):
    def test_complete_coverage(self):
        for cache, scatter in [(signed_cache(fixture()[:LIMIT]), False), (fixture(), True)]:
            evidence = verify_cache(cache)
            self.assertEqual(evidence["page_count"], 3)
            self.assertEqual(evidence["scatter"], scatter)
            self.assertEqual(evidence["trust"], "unverified")
            self.assertEqual(evidence["authenticity"], "unverified")

    def test_overlapping_vm_ranges_with_matching_hashes(self):
        cache = bytearray(fixture())
        struct.pack_into("<Q", cache, 160, VM)
        vector = cache[VECTOR:VECTOR + 72]
        struct.pack_into(">Q", vector, 32, VM)
        with self.assertRaises(ValueError):
            verify_cache(signed_cache(cache[:LIMIT], vector))

    def test_mavericks_signature_to_eof(self):
        cache = signed_cache(fixture()[:LIMIT], to_eof=True)
        self.assertEqual(verify_cache(cache)["page_count"], 3)
        for broken in (cache[:LIMIT], cache[:-1], cache + b"x"):
            with self.assertRaises(ValueError):
                verify_cache(broken)
        damaged = bytearray(cache)
        damaged[PAGE] ^= 1
        with self.assertRaises(ValueError):
            verify_cache(damaged)

    def test_damage(self):
        for offset in [64, PAGE, LIMIT - 1, LIMIT, CD, CD + 37, -1]:
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                cache = bytearray(fixture())
                cache[offset] ^= 1
                verify_cache(bytes(cache))

    def test_truncated(self):
        for end in [0, 55, LIMIT, CD, VECTOR, -1]:
            with self.subTest(end=end), self.assertRaises(ValueError):
                verify_cache(fixture()[:end])

    def test_bounds_and_coverage(self):
        for offset, value in [(LIMIT + 8, 0xffffffff), (LIMIT + 16, 8),
                              (CD + 4, 48), (CD + 16, 48), (CD + 28, 2),
                              (CD + 32, PAGE), (CD + 44, 4),
                              (VECTOR, 2), (VECTOR + 24, 1), (VECTOR + 28, 0),
                              (VECTOR + 36, 0), (VECTOR + 48, 1)]:
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                cache = bytearray(fixture())
                struct.pack_into(">I", cache, offset, value)
                verify_cache(bytes(cache))
