# platform: host-agnostic -- Python 2.7 or 3 standard library on macOS and Linux.
"""Read-only strict and opt-in slide-aware dyld shared cache verification.

Strict raw-byte verification (`verify_strict`) is the default and matches
`tools/d2_signature.py` without exempting any page mismatch. The opt-in
`verify_active_with_slide` mode checks active `x86_64` caches carrying a
`dyld_cache_slide_info` v1 table under a single global unsigned 32-bit slide
`S` and always reports `offline_integrity`, `authenticity`, and `trust` as
`"unverified"`.

Slide-info v1 rules follow `dyld-239.4` and `xnu-2422.115.4`:
- LSB-first bit order per byte, 4-byte stride
  (`update_dyld_shared_cache.cpp:2665-2667`, `vm_shared_region.c:1701-1707`).
- Unsigned 32-bit `slide` applied only to the 4-byte `uint32_t` word at each
  marked slot (`vm_shared_region.c:1460, 1496, 1684, 1708-1712`).
- On 64-bit tasks (`x86_64`), carry-out from the low 32 bits (`new < old`)
  fails with `KERN_FAILURE` (`vm_shared_region.c:1713-1723`).
- `slideInfoSize <= SANE_SLIDE_INFO_SIZE` (1 MiB,
  `vm_shared_region.c:1456, 1513`).
- Lazy paging may leave marked writable pages unslid (raw match) or slid by
  the same `S` (`vm_fault.c:2988-3008, 3543`, `vm_pageout.c:8691-8715, 8793-8808`).
"""
import hashlib
import struct

try:
    _INT_TYPES = (int, long)  # noqa: F821 (Python 2.7)
except NameError:
    _INT_TYPES = (int,)

PAGE = 4096
_MASK32 = 0xFFFFFFFF
_BITMAP_BYTES = 128                 # 4096/(8*4), update_dyld_shared_cache.cpp:2673
_SLOT_STRIDE = 4                    # sizeof(uint32_t), vm_shared_region.c:1710
_SANE_SLIDE_INFO_SIZE = 1024 * 1024  # vm_shared_region.c:1456, 1513


def _directory(data, limit):
    signature = bytearray(data[limit:])
    if len(signature) < 12:
        raise ValueError("truncated SuperBlob")
    magic, size, count = struct.unpack_from(">III", signature)
    start = 12 + count * 8
    if (magic != 0xfade0cc0 or not start <= size <= len(signature)
            or any(signature[size:])):
        raise ValueError("invalid SuperBlob bounds or padding")

    # Refuse alternate directories and unknown subblobs. A CMS wrapper is
    # opaque and its presence makes no claim about signer authenticity.
    types = {0: 0xfade0c02, 2: 0xfade0c01, 0x10000: 0xfade0b01}
    blobs = {}
    spans = []
    for i in range(count):
        kind, offset = struct.unpack_from(">II", signature, 12 + i * 8)
        if kind in blobs or kind not in types or not start <= offset <= size - 8:
            raise ValueError("unsupported or invalid signature index")
        tag, length = struct.unpack_from(">II", signature, offset)
        end = offset + length
        if tag != types[kind] or length < 8 or end > size:
            raise ValueError("invalid signature blob")
        if any(offset < right and end > left for left, right in spans):
            raise ValueError("overlapping signature blobs")
        spans.append((offset, end))
        blobs[kind] = signature[offset:end]
    if len(blobs.get(0, b"")) < 44:
        raise ValueError("missing or truncated CodeDirectory")
    return blobs


def _check_scatter(data, limit, cd, offset, end):
    table, count = struct.unpack_from("<II", data, 16)
    if table < 56 or table + 32 * count > limit:
        raise ValueError("invalid cache mapping table")
    mappings = []
    for i in range(count):
        address, size, file_offset = struct.unpack_from("<QQQ", data, table + i * 32)
        if (not size or (address | size | file_offset) % PAGE
                or address + size > 1 << 64 or file_offset + size > limit):
            raise ValueError("invalid mapping for scatter vector")
        mappings.append((file_offset, size, address))

    previous_end = 0
    for address, size in sorted((vm, size) for _, size, vm in mappings):
        if address < previous_end:
            raise ValueError("overlapping scatter mapping addresses")
        previous_end = address + size

    # Require a complete, ordered file-page partition with one entry per
    # mapping. VM gaps between mappings are legitimate.
    covered = 0
    for file_offset, size, address in sorted(mappings):
        if offset + 24 > end:
            raise ValueError("truncated scatter vector")
        pages, base, target, spare = struct.unpack_from(">IIQQ", cd, offset)
        if (file_offset != covered or base * PAGE != file_offset
                or pages * PAGE != size or target != address or spare):
            raise ValueError("scatter vector disagrees with cache mapping")
        covered += size
        offset += 24
    if covered != limit or offset + 24 > end or any(cd[offset:offset + 24]):
        raise ValueError("incomplete or unterminated scatter vector")
    return offset + 24


def _validate_structure(data):
    """Validate cache signature extent, SuperBlob, CodeDirectory, and scatter."""
    if len(data) < 56:
        raise ValueError("truncated cache header")
    limit, length = struct.unpack_from("<QQ", data, 40)
    # dyld-239.4, launch-cache/dyld_cache_format.h:41: zero means through EOF.
    if length == 0 and limit < len(data):
        length = len(data) - limit
    if not limit or limit % PAGE or limit + length != len(data):
        raise ValueError("invalid cache signature extent")
    blobs = _directory(data, limit)
    cd = blobs[0]
    version, _flags, hashes, ident, special, slots, code_limit = struct.unpack_from(
        ">7I", cd, 8
    )
    width, algorithm, platform, shift, spare = struct.unpack_from(">4BI", cd, 36)
    header = {0x20001: 44, 0x20100: 48, 0x20200: 52}.get(version)
    if (not header or len(cd) < header or spare or platform
            or (width, algorithm, shift) != (20, 1, 12)):
        raise ValueError("unsupported CodeDirectory format")
    if version >= 0x20200 and any(cd[48:52]):
        raise ValueError("unsupported CodeDirectory team identifier")
    if code_limit != limit or slots * PAGE != limit or hashes + slots * width != len(cd):
        raise ValueError("incomplete CodeDirectory page coverage")
    end = hashes - special * width
    if not header <= ident < end or not cd[ident] or 0 not in cd[ident:end]:
        raise ValueError("invalid CodeDirectory identifier")
    if special != (2 if 2 in blobs else 0):
        raise ValueError("unsupported CodeDirectory special slots")
    if special and (any(cd[hashes - width:hashes])
                    or cd[end:end + width] != hashlib.sha1(blobs[2]).digest()):
        raise ValueError("invalid requirements slot")

    scatter = struct.unpack_from(">I", cd, 44)[0] if header >= 48 else 0
    if scatter:
        if not header <= scatter < end:
            raise ValueError("invalid scatter offset")
        vector_end = _check_scatter(data, limit, cd, scatter, end)
        if ident < vector_end and (ident >= scatter or 0 not in cd[ident:scatter]):
            raise ValueError("scatter overlaps identifier")

    return cd, hashes, width, slots, limit, bool(scatter)


def verify_strict(data):
    """Verify the embedded directory and every raw 4 KiB cache page (default)."""
    cd, hashes, width, slots, _limit, has_scatter = _validate_structure(data)
    for slot in range(slots):
        start = slot * PAGE
        digest = hashlib.sha1(data[start:start + PAGE]).digest()
        pos = hashes + slot * width
        if cd[pos:pos + width] != digest:
            raise ValueError("cache page hash mismatch at file offset {:#x}".format(start))
    return {
        "mode": "offline-strict",
        "structure": "verified",
        "pages": "verified",
        "page_count": slots,
        "algorithm": "sha1",
        "scatter": has_scatter,
        "offline_integrity": "verified-bytes-only",
        "authenticity": "unverified",
        "trust": "unverified",
    }


def _parse_mappings(data, limit):
    table, count = struct.unpack_from("<II", data, 16)
    if count != 3 or table < 72 or table + 32 * count > limit:
        raise ValueError("invalid mapping table")
    mappings = []
    cursor = 0
    for i, expected in enumerate((5, 3, 1)):
        size, start, maximum, initial = struct.unpack_from("<QQII", data, table + 32 * i + 8)
        if (start != cursor or size == 0 or size % PAGE or start + size > limit
                or maximum != expected or initial != expected):
            raise ValueError("invalid mapping shape")
        mappings.append((start, size))
        cursor += size
    if cursor != limit:
        raise ValueError("mappings do not cover code limit")
    return mappings


def parse_slide_table(data, arch, mapping1, mapping2, limit):
    """Validate and parse dyld_cache_slide_info v1, or return None if absent."""
    if len(data) < 72:
        raise ValueError("truncated cache header")
    offset, size = struct.unpack_from("<QQ", data, 56)
    if offset == 0 and size == 0:
        return None
    if offset == 0 or size == 0:
        raise ValueError("half-set slide info offset or size")
    if arch == "i386":
        # update_dyld_shared_cache.cpp:2404: SharedCache<x86>::addCacheSlideInfo() == false.
        raise ValueError("unexpected slide table for i386")
    if arch != "x86_64":
        raise ValueError("unsupported architecture: {}".format(arch))

    if size > _SANE_SLIDE_INFO_SIZE:
        raise ValueError("slide info size exceeds SANE_SLIDE_INFO_SIZE (1 MiB)")
    m2_start, m2_size = mapping2
    if offset < m2_start or offset + size > m2_start + m2_size or offset + size > limit:
        raise ValueError("slide table outside read-only mapping[2]")
    if size < 24:
        raise ValueError("truncated slide table header")

    table = data[offset:offset + size]
    version, toc_off, toc_count, entries_off, entries_count, entries_size = (
        struct.unpack_from("<6I", table)
    )
    writable_pages = mapping1[1] // PAGE
    if version != 1:
        raise ValueError("unsupported slide table version: {}".format(version))
    if entries_size != _BITMAP_BYTES:
        raise ValueError("unsupported slide bitmap width: {}".format(entries_size))
    if toc_count != writable_pages:
        raise ValueError("slide toc_count disagrees with writable mapping pages")
    if not (0 < entries_count <= toc_count):
        raise ValueError("invalid slide entries_count")
    if (toc_off < 24 or toc_off + toc_count * 2 > entries_off
            or entries_off + entries_count * entries_size > size):
        raise ValueError("invalid slide table layout bounds")

    indices = []
    for i in range(toc_count):
        idx = struct.unpack_from("<H", table, toc_off + 2 * i)[0]
        if idx >= entries_count:
            raise ValueError("slide toc index out of range")
        indices.append(idx)

    raw_table = bytearray(table)
    bitmaps = [
        bytes(raw_table[entries_off + i * entries_size:entries_off + (i + 1) * entries_size])
        for i in range(entries_count)
    ]
    return {"indices": indices, "bitmaps": bitmaps}


def iter_slot_offsets(bitmap):
    """Return sorted byte offsets for marked uint32_t slots in a 128-byte bitmap.

    Follows update_dyld_shared_cache.cpp:2665-2667 and vm_shared_region.c:1701-1710:
    LSB-first bit order per byte, 4-byte stride and 4-byte uint32_t width.
    Indices 0..1023 map to disjoint in-page offsets 0..4092.
    """
    raw = bytearray(bitmap)
    if len(raw) != _BITMAP_BYTES:
        raise ValueError("invalid bitmap length")
    offsets = []
    for byte_idx, value in enumerate(raw):
        if value == 0:
            continue
        for bit_idx in range(8):
            if value & (1 << bit_idx):
                offsets.append((byte_idx * 8 + bit_idx) * _SLOT_STRIDE)
    return offsets


def _unslide_page(page_bytes, slot_offsets, slide, is_64):
    buf = bytearray(page_bytes)
    for off in slot_offsets:
        new_val = struct.unpack_from("<I", buf, off)[0]
        old_val = (new_val - slide) & _MASK32
        if is_64 and new_val < old_val:
            # vm_shared_region.c:1713-1723: 32-bit carry-out fails with KERN_FAILURE.
            raise ValueError(
                "32-bit carry-out on 64-bit slide slot at page offset {:#x}".format(off)
            )
        struct.pack_into("<I", buf, off, old_val)
    return buf


def verify_active_with_slide(data, arch, slide):
    """Opt-in active cache check using a single global unsigned uint32_t slide S.

    Always leaves `offline_integrity`, `authenticity`, and `trust` unverified.
    """
    if isinstance(slide, bool) or not isinstance(slide, _INT_TYPES):
        raise ValueError("slide must be an integer")
    if slide < 0 or slide > _MASK32:
        raise ValueError("slide must be an unsigned 32-bit integer (0..0xFFFFFFFF)")
    norm_slide = int(slide)

    cd, hashes, width, slots, limit, has_scatter = _validate_structure(data)
    if len(data) < 72:
        raise ValueError("truncated cache header")
    mappings = _parse_mappings(data, limit)
    slide_table = parse_slide_table(data, arch, mappings[1], mappings[2], limit)

    if slide_table is None:
        verify_strict(data)
        return {
            "mode": "active-slide-aware",
            "structure": "verified",
            "pages": "verified",
            "page_count": slots,
            "algorithm": "sha1",
            "scatter": has_scatter,
            "slide_bytes": None,
            "unslid_marked_pages": 0,
            "slid_marked_pages": 0,
            "offline_integrity": "unverified",
            "authenticity": "unverified",
            "trust": "unverified",
        }

    is_64 = (arch == "x86_64")
    m1_start, m1_size = mappings[1]
    m1_end = m1_start + m1_size
    zero_bitmap = b"\x00" * _BITMAP_BYTES
    unslid_marked = 0
    slid_marked = 0

    for slot in range(slots):
        start = slot * PAGE
        page = data[start:start + PAGE]
        expected = cd[hashes + slot * width:hashes + (slot + 1) * width]
        raw_match = (hashlib.sha1(page).digest() == expected)

        if not (m1_start <= start < m1_end):
            if not raw_match:
                raise ValueError(
                    "cache page hash mismatch outside writable mapping at file offset {:#x}".format(
                        start
                    )
                )
            continue

        rel_page = (start - m1_start) // PAGE
        bitmap = slide_table["bitmaps"][slide_table["indices"][rel_page]]
        if bitmap == zero_bitmap:
            if not raw_match:
                raise ValueError(
                    "unmarked writable page hash mismatch at file offset {:#x}".format(start)
                )
            continue

        if raw_match:
            unslid_marked += 1
            continue

        if norm_slide == 0:
            raise ValueError(
                "marked writable page mismatch with zero slide at file offset {:#x}".format(start)
            )

        slot_offsets = iter_slot_offsets(bitmap)
        unslid = _unslide_page(page, slot_offsets, norm_slide, is_64)
        if hashlib.sha1(unslid).digest() != expected:
            raise ValueError(
                "marked writable page failed slide-aware check at file offset {:#x}".format(start)
            )
        slid_marked += 1

    return {
        "mode": "active-slide-aware",
        "structure": "verified",
        "pages": "verified-with-slide",
        "page_count": slots,
        "algorithm": "sha1",
        "scatter": has_scatter,
        "slide_bytes": norm_slide,
        "unslid_marked_pages": unslid_marked,
        "slid_marked_pages": slid_marked,
        "offline_integrity": "unverified",
        "authenticity": "unverified",
        "trust": "unverified",
    }
