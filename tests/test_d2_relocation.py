# platform: host-agnostic -- Python 2.7 or 3 standard library on macOS and Linux.
"""Synthetic unit tests for opt-in x86_64 slide-aware cache verification."""
import hashlib
import mmap
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(
    0,
    os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"),
)
from d2_relocation import (
    PAGE,
    iter_slot_offsets,
    verify_active_with_slide,
    verify_strict,
)

MASK32 = 0xFFFFFFFF
MASK64 = (1 << 64) - 1


def _set_bitmap_bit(bitmap, byte_off):
    assert byte_off % 4 == 0 and 0 <= byte_off < PAGE
    bit_index = byte_off // 4
    bitmap[bit_index // 8] |= (1 << (bit_index % 8))


def _sign_cache(payload, ident=b"synthetic.cache\x00"):
    """Build a minimal legacy CodeDirectory SuperBlob (v0x20100 + scatter)."""
    limit = len(payload)
    assert limit % PAGE == 0
    table, count = struct.unpack_from("<II", payload, 16)
    slots = limit // PAGE

    scatter = bytearray()
    mappings = []
    for i in range(count):
        addr, size, file_off = struct.unpack_from("<QQQ", payload, table + i * 32)
        mappings.append((file_off, size, addr))
    for file_off, size, addr in sorted(mappings):
        scatter += struct.pack(">IIQQ", size // PAGE, file_off // PAGE, addr, 0)
    scatter += b"\x00" * 24

    ident_off = 48
    scatter_off = ident_off + len(ident)
    hashes_off = scatter_off + len(scatter)
    hashes = bytearray()
    for s in range(slots):
        hashes += hashlib.sha1(payload[s * PAGE:(s + 1) * PAGE]).digest()
    cd_len = hashes_off + len(hashes)

    cd = struct.pack(
        ">9I4B2I",
        0xfade0c02, cd_len, 0x20100, 0,
        hashes_off, ident_off, 0, slots, limit,
        20, 1, 0, 12,
        0, scatter_off,
    )
    cd += ident + bytes(scatter) + bytes(hashes)

    sb_len = 12 + 8 + len(cd)
    out = bytearray(payload)
    struct.pack_into("<QQ", out, 40, limit, sb_len)
    p0_hash = hashlib.sha1(out[0:PAGE]).digest()
    cd_mut = bytearray(cd)
    cd_mut[hashes_off:hashes_off + 20] = p0_hash
    sb = struct.pack(">III II", 0xfade0cc0, sb_len, 1, 0, 20) + bytes(cd_mut)
    return bytes(out) + bytes(sb)


def _make_cache(arch="x86_64", bitmaps_per_page=None, ptr_values=None,
                slide_version=1, entries_size=128, toc_count_override=None,
                entries_count_override=None, toc_off_override=None,
                entries_off_override=None, table_size_override=None,
                table_off_override=None, half_set=None, m2_pages=1):
    """Build a synthetic cache: m0=1 page (r-x), m1=3 pages (rw-), m2=m2_pages (r--)."""
    total_pages = 4 + m2_pages
    d = bytearray(total_pages * PAGE)
    struct.pack_into("<II", d, 16, 128, 3)
    for i, (start, size, prot) in enumerate(((0, 1, 5), (1, 3, 3), (4, m2_pages, 1))):
        struct.pack_into(
            "<QQQII", d, 128 + i * 32,
            (start + 100) * PAGE, size * PAGE, start * PAGE, prot, prot,
        )

    if ptr_values:
        for (wp_idx, byte_off), val in ptr_values.items():
            if byte_off <= PAGE - 8:
                struct.pack_into("<Q", d, (1 + wp_idx) * PAGE + byte_off, val & MASK64)
            else:
                struct.pack_into("<I", d, (1 + wp_idx) * PAGE + byte_off, val & MASK32)

    if bitmaps_per_page is not None:
        unique = []
        indices = []
        for bm in bitmaps_per_page:
            key = bytes(bm)
            if key not in unique:
                unique.append(key)
            indices.append(unique.index(key))

        toc_off = 24 if toc_off_override is None else toc_off_override
        toc_count = len(bitmaps_per_page) if toc_count_override is None else toc_count_override
        # update_dyld_shared_cache.cpp:2680: 128-byte aligned entries_offset.
        default_entries_off = (toc_off + 2 * toc_count + 127) & (-128)
        entries_off = default_entries_off if entries_off_override is None else entries_off_override
        entries_count = len(unique) if entries_count_override is None else entries_count_override

        table = bytearray(max(entries_off + len(unique) * 128, 24))
        struct.pack_into(
            "<6I", table, 0, slide_version, toc_off, toc_count,
            entries_off, entries_count, entries_size,
        )
        for i, idx in enumerate(indices):
            pos = toc_off + 2 * i
            if pos + 2 <= len(table):
                struct.pack_into("<H", table, pos, idx)
        for i, bm in enumerate(unique):
            pos = entries_off + i * 128
            if pos + len(bm) <= len(table):
                table[pos:pos + len(bm)] = bm

        t_off = 4 * PAGE if table_off_override is None else table_off_override
        t_size = len(table) if table_size_override is None else table_size_override
        if half_set == "offset_only":
            struct.pack_into("<QQ", d, 56, t_off, 0)
        elif half_set == "size_only":
            struct.pack_into("<QQ", d, 56, 0, t_size)
        else:
            struct.pack_into("<QQ", d, 56, t_off, t_size)
            if t_off + len(table) <= total_pages * PAGE and t_off >= 0:
                d[t_off:t_off + len(table)] = table
    elif arch == "x86_64":
        struct.pack_into("<QQ", d, 56, 0, 0)

    return _sign_cache(bytes(d))


def _slide_slots_u32(signed_bytes, wp_idx, slot_offsets, slide):
    """Apply vm_shared_region.c:1710-1712 unsigned uint32_t addition."""
    buf = bytearray(signed_bytes)
    base = (1 + wp_idx) * PAGE
    for off in slot_offsets:
        val = struct.unpack_from("<I", buf, base + off)[0]
        struct.pack_into("<I", buf, base + off, (val + slide) & MASK32)
    return bytes(buf)


def _bm(*offsets):
    b = bytearray(128)
    for off in offsets:
        _set_bitmap_bit(b, off)
    return b


class RelocationVerifierTests(unittest.TestCase):
    def setUp(self):
        self.slide = 0x12340000
        self.clean_bms = [_bm(0x10), _bm(), _bm(0x20, 0x40)]
        self.ptrs = {
            (0, 0x10): 0x00007fff80001000,
            (2, 0x20): 0x00007fff80002000,
            (2, 0x40): 0x00007fff80003000,
        }
        self.base_x86_64 = _make_cache("x86_64", self.clean_bms, self.ptrs)

    def _slid_both(self, cache=None, slide=None):
        c = self.base_x86_64 if cache is None else cache
        s = self.slide if slide is None else slide
        c = _slide_slots_u32(c, 0, [0x10], s)
        c = _slide_slots_u32(c, 2, [0x20, 0x40], s)
        return c

    def test_clean_strict_offline_x86_64(self):
        strict = verify_strict(self.base_x86_64)
        self.assertEqual(strict["mode"], "offline-strict")
        self.assertEqual(strict["pages"], "verified")
        self.assertEqual(strict["offline_integrity"], "verified-bytes-only")
        self.assertEqual(strict["authenticity"], "unverified")
        self.assertEqual(strict["trust"], "unverified")

        active = verify_active_with_slide(self.base_x86_64, "x86_64", 0)
        self.assertEqual(active["mode"], "active-slide-aware")
        self.assertEqual(active["pages"], "verified-with-slide")
        self.assertEqual(active["slide_bytes"], 0)
        self.assertEqual(active["unslid_marked_pages"], 2)
        self.assertEqual(active["slid_marked_pages"], 0)
        self.assertEqual(active["offline_integrity"], "unverified")
        self.assertEqual(active["authenticity"], "unverified")
        self.assertEqual(active["trust"], "unverified")

    @unittest.skipIf(sys.version_info[0] < 3, "d2_signature requires Python 3")
    def test_strict_matches_d2_signature_on_py3(self):
        from d2_signature import verify_cache

        ref = verify_cache(self.base_x86_64)
        got = verify_strict(self.base_x86_64)
        for key in ("structure", "pages", "page_count", "algorithm", "scatter",
                    "authenticity", "trust"):
            self.assertEqual(got[key], ref[key])
        slid = self._slid_both()
        self.assertRaises(ValueError, verify_cache, slid)
        self.assertRaises(ValueError, verify_strict, slid)

    def test_valid_single_slide_x86_64_and_mmap(self):
        slid = self._slid_both()
        self.assertRaises(ValueError, verify_strict, slid)
        res = verify_active_with_slide(slid, "x86_64", self.slide)
        self.assertEqual(res["pages"], "verified-with-slide")
        self.assertEqual(res["slide_bytes"], self.slide)
        self.assertEqual(res["unslid_marked_pages"], 0)
        self.assertEqual(res["slid_marked_pages"], 2)
        self.assertEqual(res["offline_integrity"], "unverified")

        fd, path = tempfile.mkstemp(prefix="d2-reloc-")
        try:
            os.write(fd, slid)
            os.close(fd)
            with open(path, "rb") as f:
                mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
                try:
                    self.assertEqual(
                        verify_active_with_slide(mm, "x86_64", self.slide)["pages"],
                        "verified-with-slide",
                    )
                finally:
                    mm.close()
        finally:
            if os.path.exists(path):
                os.unlink(path)

    def test_upper_32_bits_not_slid_and_tamper_rejected(self):
        slid = bytearray(self._slid_both())
        upper = struct.unpack_from("<I", slid, PAGE + 0x14)[0]
        self.assertEqual(upper, 0x00007fff)
        slid[PAGE + 0x14] ^= 0x01
        self.assertRaises(ValueError, verify_active_with_slide, bytes(slid), "x86_64", self.slide)

    def test_32bit_carry_out_rejected_on_x86_64(self):
        bms = [_bm(0x10), _bm(), _bm()]
        c = _make_cache("x86_64", bms, {(0, 0x10): 0x00007fffFFFFFFF0})
        slid = _slide_slots_u32(c, 0, [0x10], 0x20)
        self.assertRaises(ValueError, verify_active_with_slide, slid, "x86_64", 0x20)

    def test_lazy_paging_mixed_boot(self):
        mixed = _slide_slots_u32(self.base_x86_64, 2, [0x20, 0x40], self.slide)
        self.assertRaises(ValueError, verify_strict, mixed)
        res = verify_active_with_slide(mixed, "x86_64", self.slide)
        self.assertEqual(res["pages"], "verified-with-slide")
        self.assertEqual(res["unslid_marked_pages"], 1)
        self.assertEqual(res["slid_marked_pages"], 1)

    def test_zero_slide_failure(self):
        slid = self._slid_both()
        self.assertRaises(ValueError, verify_active_with_slide, slid, "x86_64", 0)

    def test_tampered_non_bitmap_byte_on_marked_page(self):
        slid = bytearray(self._slid_both())
        slid[PAGE + 0x100] ^= 0x01
        self.assertRaises(ValueError, verify_active_with_slide, bytes(slid), "x86_64", self.slide)

    def test_tampered_bitmap_slot_wrong_slide(self):
        slid = _slide_slots_u32(self.base_x86_64, 0, [0x10], self.slide)
        slid = _slide_slots_u32(slid, 2, [0x20, 0x40], self.slide + 8)
        self.assertRaises(ValueError, verify_active_with_slide, slid, "x86_64", self.slide)

    def test_partially_slid_marked_page(self):
        partial = _slide_slots_u32(self.base_x86_64, 0, [0x10], self.slide)
        partial = _slide_slots_u32(partial, 2, [0x20], self.slide)
        self.assertRaises(ValueError, verify_active_with_slide, partial, "x86_64", self.slide)

    def test_tampered_unmarked_pages(self):
        for offset in (0x200, 2 * PAGE + 0x10, 4 * PAGE + 0x500):
            bad = bytearray(self._slid_both())
            bad[offset] ^= 0x80
            self.assertRaises(ValueError, verify_active_with_slide, bytes(bad), "x86_64", self.slide)

    def test_trailing_slot_4092_accepted_in_page(self):
        bms = [_bm(4092), _bm(), _bm()]
        self.assertEqual(iter_slot_offsets(bms[0]), [4092])
        c = _make_cache("x86_64", bms, {(0, 4092): 0x80001000})
        slid = _slide_slots_u32(c, 0, [4092], self.slide)
        res = verify_active_with_slide(slid, "x86_64", self.slide)
        self.assertEqual(res["pages"], "verified-with-slide")
        self.assertEqual(res["slid_marked_pages"], 1)

    def test_adjacent_bits_disjoint_u32_accepted(self):
        bms = [_bm(0x10, 0x14), _bm(), _bm()]
        self.assertEqual(iter_slot_offsets(bms[0]), [0x10, 0x14])
        c = _make_cache("x86_64", bms, {(0, 0x10): 0x0000100000002000})
        slid = _slide_slots_u32(c, 0, [0x10, 0x14], self.slide)
        res = verify_active_with_slide(slid, "x86_64", self.slide)
        self.assertEqual(res["pages"], "verified-with-slide")
        self.assertEqual(res["slid_marked_pages"], 1)

    def test_malformed_and_out_of_bounds_slide_tables(self):
        bms = [_bm(0x10), _bm(), _bm()]
        cases = [
            {"table_size_override": 20},
            {"slide_version": 2},
            {"entries_size": 64},
            {"toc_count_override": 2},
            {"entries_count_override": 0},
            {"entries_count_override": 4},
            {"toc_off_override": 20},
            {"entries_off_override": 26},
            {"table_size_override": 128 + 128},
            {"table_off_override": 3 * PAGE},
            {"half_set": "offset_only"},
            {"half_set": "size_only"},
        ]
        for kwargs in cases:
            c = _make_cache("x86_64", bms, **kwargs)
            self.assertRaises(ValueError, verify_active_with_slide, c, "x86_64", 0)

        c_idx = _make_cache("x86_64", bms, entries_count_override=1)
        self.assertRaises(ValueError, verify_active_with_slide, c_idx, "x86_64", 0)

        c_big = _make_cache("x86_64", bms, m2_pages=257, table_size_override=257 * PAGE)
        self.assertRaises(ValueError, verify_active_with_slide, c_big, "x86_64", 0)

    def test_i386_absent_table_control(self):
        c_i386 = _make_cache("i386", None)
        self.assertEqual(verify_strict(c_i386)["pages"], "verified")
        res = verify_active_with_slide(c_i386, "i386", self.slide)
        self.assertEqual(res["pages"], "verified")
        self.assertIsNone(res["slide_bytes"])
        self.assertEqual(res["unslid_marked_pages"], 0)
        self.assertEqual(res["slid_marked_pages"], 0)
        self.assertEqual(res["offline_integrity"], "unverified")

        bad = bytearray(c_i386)
        bad[PAGE + 0x10] ^= 0x01
        self.assertRaises(ValueError, verify_active_with_slide, bytes(bad), "i386", self.slide)

        bad_tbl = _make_cache("i386", [_bm(0x10), _bm(), _bm()])
        self.assertRaises(ValueError, verify_active_with_slide, bad_tbl, "i386", 0)

    def test_invalid_slide_values_rejected(self):
        for bad_slide in (True, False, "0", -1, 0x100000000):
            self.assertRaises(
                ValueError, verify_active_with_slide, self.base_x86_64, "x86_64", bad_slide
            )
