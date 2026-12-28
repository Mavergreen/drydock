# platform: host-agnostic -- Python 2.7 or 3 standard library on macOS and Linux.
"""Read-only image lookup for staged Intel dyld v1 shared caches."""

from bisect import bisect_left
import binascii
import re
from struct import unpack_from

# magic, Mach-O magic, CPU type, header size, segment command, register format
_ARCH = {
    "x86_64": (b"dyld_v1  x86_64\0", 0xfeedfacf, 0x1000007, 32, 0x19, "Q"),
    "i386": (b"dyld_v1    i386\0", 0xfeedface, 7, 28, 1, "I"),
}


def _require(condition, reason):
    if not condition:
        raise ValueError(reason)


def _name(data, start, end):
    stop = data.find(b"\0", start, end)
    _require(stop > start and data[start:start+1] == b"/", "invalid install name")
    return data[start:stop].decode("utf-8")


def _disjoint(ranges):
    end = 0
    for start, size in sorted(ranges):
        _require(start >= end, "overlapping cache ranges")
        end = start + size


class Cache:
    def __init__(self, data, arch):
        _require(arch in _ARCH, "unsupported cache architecture")
        magic, self.magic, self.cpu, self.header, self.segment, self.word = _ARCH[arch]
        _require(len(data) >= 48 and data[:16] == magic, "wrong cache magic")
        maps, count, images, total = unpack_from("<4I", data, 16)
        signature, = unpack_from("<Q", data, 40)
        end = signature or len(data)
        _require(48 <= maps and count and maps + 32*count <= images
                 and images + 32*total <= end <= len(data), "invalid cache tables")
        self.data = data
        self.mappings = []
        limit = 1 << (64 if self.word == "Q" else 32)
        for pos in range(maps, maps + 32*count, 32):
            vm, length, file = unpack_from("<3Q", data, pos)
            _require(length and vm + length <= limit and file + length <= end,
                     "invalid cache mapping")
            self.mappings.append((vm, length, file))
        _disjoint((vm, length) for vm, length, file in self.mappings)
        _disjoint((file, length) for vm, length, file in self.mappings)
        self.images = {}
        for pos in range(images, images + 32*total, 32):
            address, name = unpack_from("<Q16xI", data, pos)
            path = _name(data, name, end)
            _require(path not in self.images, "ambiguous cached image")
            self._translate(address, self.header)
            self.images[path] = address
        # Multiple index names may alias the same header.
        self.headers = sorted(set(self.images.values()))

    def _translate(self, address, size):
        for vm, length, file in self.mappings:
            if vm <= address and address + size <= vm + length:
                return file + address - vm
        raise ValueError("unmapped cache range")

    def locate(self, path, uuid, offset, size):
        """Translate an image-relative virtual range to its cache file offset."""
        _require(isinstance(path, str) and path.startswith("/") and "\0" not in path
                 and isinstance(uuid, str) and re.match(r"[0-9a-f]{32}\Z", uuid)
                 and type(offset) is int and offset >= 0 and type(size) is int
                 and size > 0, "invalid image lookup")
        address = self.images[path]
        base = self._translate(address, self.header)
        data = self.data
        magic, cpu, subtype, kind, count, length = unpack_from("<6I", data, base)
        _require(subtype & 0xffffff == 3, "unsupported CPU subtype")
        _require((magic, cpu, kind) == (self.magic, self.cpu, 6), "wrong Mach-O identity")
        self._translate(address, self.header + length)
        pos = base + self.header
        end = pos + length
        target = address + offset
        found_uuid = found_name = header_backed = False
        segments = []
        result = None
        for _ in range(count):
            _require(pos + 8 <= end, "truncated load command")
            cmd, n = unpack_from("<II", data, pos)
            _require(n >= 8 and n % 4 == 0 and pos + n <= end, "invalid load command")
            if cmd == 0x1b:  # LC_UUID
                _require(n == 24 and not found_uuid and binascii.hexlify(data[pos+8:pos+24]).decode("ascii") == uuid,
                         "invalid image UUID")
                found_uuid = True
            elif cmd == 0xd:  # LC_ID_DYLIB
                _require(n >= 24 and not found_name, "invalid dylib identity")
                name, = unpack_from("<I", data, pos + 8)
                _require(24 <= name < n and _name(data, pos + name, pos + n) == path,
                         "wrong dylib install name")
                found_name = True
            elif cmd in (1, 0x19):
                fixed, section = (72, 80) if cmd == 0x19 else (56, 68)
                _require(cmd == self.segment and n >= fixed, "invalid segment command")
                vm, span, file, backed = unpack_from("<4" + self.word, data, pos + 24)
                sections, = unpack_from("<I", data, pos + fixed - 8)
                _require(n == fixed + sections*section and backed <= span,
                         "invalid segment bounds")
                if backed:
                    # Mavericks can leave the unoptimized __LINKEDIT size
                    # in the command after packing the final mapping. Validate
                    # its start but never use this shared segment for evidence.
                    linkedit = data[pos+8:pos+24] == b"__LINKEDIT" + b"\0" * 6
                    if linkedit:
                        initial, = unpack_from("<I", data, pos + fixed - 12)
                        _require(not sections and initial == 1 and backed == span and
                                 vm != address and
                                 vm + backed <= 1 << (64 if self.word == "Q" else 32),
                                 "invalid shared linkedit")
                    mapped = self._translate(vm, 1 if linkedit else backed)
                    # dyld-239.4 LinkEditOptimizer leaves __TEXT at file offset
                    # zero. Only the header-bearing segment can use this form.
                    if (file == 0 and vm == address and
                            data[pos+8:pos+24] == b"__TEXT" + b"\0" * 10):
                        file = mapped
                    _require(mapped == file, "segment mapping mismatch")
                    first = bisect_left(self.headers, vm)
                    last = bisect_left(self.headers, vm + backed)
                    _require(self.headers[first:last] == ([address] if vm == address else []),
                             "segment overlaps another image header")
                    segments.append((vm, backed))
                    if address == vm and self.header + length <= backed:
                        header_backed = True
                    if not linkedit and vm <= target and target + size <= vm + backed:
                        result = file + target - vm
            pos += n
        _disjoint(segments)
        _require(pos == end and found_uuid and found_name and header_backed,
                 "incomplete image identity or commands")
        _require(result is not None, "range outside file-backed image")
        return result
