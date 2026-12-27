# platform: host-agnostic -- Python 3 standard library on macOS and Linux.
"""Inspect staged universal dylibs against the five D2 targets' D1 format."""

import hashlib
import re
import struct


_CPUS = {0x01000007: ("x86_64", 0xfeedfacf, 32), 7: ("i386", 0xfeedface, 28)}


def _slices(data):
    # The two-entry fat_arch table is big endian. Both inner headers are little endian.
    if len(data) < 48 or struct.unpack_from(">II", data) != (0xcafebabe, 2):
        raise ValueError("expected two fat Mach-O slices")
    slices = {}
    for entry in (8, 28):
        cpu, subtype, start, size, align = struct.unpack_from(">5I", data, entry)
        if cpu not in _CPUS or subtype & 0xffffff != 3:
            raise ValueError("unsupported CPU")
        arch, magic, header_size = _CPUS[cpu]
        end = start + size
        if (start < 48 or size < header_size or end > len(data)
                or align > 31 or start % (1 << align)):
            raise ValueError("invalid slice range or alignment")
        if arch in slices or any(start < b and a < end for a, b in slices.values()):
            raise ValueError("duplicate or overlapping slices")
        if struct.unpack_from("<4I", data, start) != (magic, cpu, subtype, 6):
            raise ValueError("expected matching Mach-O dylib header")
        slices[arch] = (start, end)
    return slices


def _manifest(raw, path):
    # Accept the simple unquoted, ordered subset used by the five manifests.
    if re.search(rb"[^\t\n -~]", raw):
        raise ValueError("unsupported manifest character")
    rows = [line.split() for line in raw.decode("ascii").split("\n")
            if line.strip() and not line.lstrip().startswith("#")]
    if len(rows) < 6:
        raise ValueError("incomplete manifest")
    version, target, source, base, result, signature = rows[:6]
    if (version != ["format", "drydock-patch", "1"]
            or not path.startswith("/") or target != ["target", path]
            or len(source) != 3 or source[0] != "source"
            or signature != ["signature", "removed"]):
        raise ValueError("unexpected manifest header or target")
    if (len(base) != 4 or base[:2] != ["base", "sha256"] or base[3] != "13F1911"
            or len(result) != 3 or result[:2] != ["result", "sha256"]
            or base[2] == result[2]
            or not all(re.fullmatch("[0-9a-f]{64}", h) for h in (base[2], result[2]))):
        raise ValueError("invalid manifest build or hashes")

    hunks = []
    in_group = False
    for fields in rows[6:]:
        if fields[0] == "group":
            in_group = True
            continue
        if not in_group or fields[0] != "hunk" or len(fields) != 5:
            raise ValueError("expected grouped D1 hunks")
        _, arch, offset, original, patched = fields
        if (not re.fullmatch("0x[0-9a-f]{1,16}", offset)
                or len(original) != len(patched) or original == patched
                or not all(re.fullmatch("(?:[0-9a-f]{2})+", h) for h in (original, patched))):
            raise ValueError("invalid hunk offset or bytes")
        hunks.append((arch, int(offset, 16), original, patched))
    return {"original": base[2], "patched": result[2]}, hunks


def expected_hunks(manifest, path):
    """Cache correspondence remains checkable without a staged file."""
    _, hunks = _manifest(manifest, path)
    return [dict(arch=a, offset=o, original=x, patched=y) for a, o, x, y in hunks]


def inspect_file(data: bytes, manifest: bytes, path: str) -> dict:
    """Keep individual observations even when the file digest is unknown."""
    hashes, hunks = _manifest(manifest, path)
    slices = _slices(data)
    if {h[0] for h in hunks} != slices.keys():
        raise ValueError("expected hunks for both architectures")
    ends = {}
    for arch, offset, original, _ in sorted(hunks):
        if offset < ends.get(arch, 0):
            raise ValueError("overlapping D1 hunks")
        ends[arch] = offset + len(original) // 2
        start, limit = slices[arch]
        if start + ends[arch] > limit:
            raise ValueError("hunk outside slice")

    observations = []
    for arch, offset, original, patched in hunks:
        pos = slices[arch][0] + offset
        observed = data[pos:pos + len(original) // 2].hex()
        state = {original: "original", patched: "patched"}.get(observed, "unresolved")
        observations.append(dict(arch=arch, offset=offset, original=original,
                                 patched=patched, state=state))

    digest = hashlib.sha256(data).hexdigest()
    states = {h["state"] for h in observations}
    state = "mixed" if states == {"original", "patched"} else "unresolved"
    for candidate, expected in hashes.items():
        if digest == expected and states == {candidate}:
            state = candidate
    return {"sha256": digest, "state": state, "hunks": observations}
