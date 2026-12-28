# platform: host-agnostic -- Python 3 standard library on macOS and Linux.
"""Read-only page integrity checks for legacy dyld cache CodeDirectories.

Signer identity, CMS validation and trust policy are external to this check.
"""
import hashlib
import struct


PAGE = 4096


def _directory(data, limit):
    signature = data[limit:]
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


def verify_cache(data: bytes) -> dict:
    """Verify the embedded directory and every 4 KiB cache page."""
    if len(data) < 56:
        raise ValueError("truncated cache header")
    limit, length = struct.unpack_from("<QQ", data, 40)
    # dyld-239.4, launch-cache/dyld_cache_format.h: zero means through EOF.
    if length == 0 and limit < len(data):
        length = len(data) - limit
    if not limit or limit % PAGE or limit + length != len(data):
        raise ValueError("invalid cache signature extent")
    data = memoryview(data)
    blobs = _directory(data, limit)
    cd = blobs[0]
    version, _flags, hashes, ident, special, slots, code_limit = struct.unpack_from(">7I", cd, 8)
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

    for slot in range(slots):
        start = slot * PAGE
        digest = hashlib.sha1(data[start:start + PAGE]).digest()
        pos = hashes + slot * width
        if cd[pos:pos + width] != digest:
            raise ValueError(f"cache page hash mismatch at file offset {start:#x}")
    return {"structure": "verified", "pages": "verified", "page_count": slots,
            "algorithm": "sha1", "scatter": bool(scatter),
            "authenticity": "unverified", "trust": "unverified"}
