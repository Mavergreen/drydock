# platform: macOS-only -- Mavericks system Python 2.7 or Python 3. Read only.
from __future__ import print_function
import binascii
import hashlib
import mmap
import struct
import os
import sys
sys.path.insert(0, os.path.abspath('tools'))
from d2_cache import Cache
from d2_signature import verify_cache

targets = (b'/usr/lib/libxml2.2.dylib', b'/usr/lib/libicucore.A.dylib',
           b'/usr/lib/libxslt.1.dylib',
           b'/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation',
           b'/usr/lib/libarchive.2.dylib')


def summary(data, arch):
    magic = {'i386': b'dyld_v1    i386\0', 'x86_64': b'dyld_v1  x86_64\0'}
    if data[:16] != magic[arch]:
        raise ValueError('unexpected format')
    maps, count, start, total = struct.unpack_from('<4I', data, 16)
    if not (count and 48 <= maps and maps + count * 32 <= start and
            total and start + total * 32 <= len(data)):
        raise ValueError('invalid table')
    base = struct.unpack_from('<Q', data, maps)[0]
    found = {}
    for i in range(total):
        address, name = struct.unpack_from('<Q16xI', data, start + 32*i)
        stop = data.find(b'\0', name, name+4096)
        if stop <= name:
            raise ValueError('invalid name')
        path = data[name:stop]
        if path in targets:
            if path in found or address < base:
                raise ValueError('invalid image')
            found[path] = address - base
    # Ignore unrelated images, rebuild timestamps and absolute load addresses.
    layout = ','.join(str(found.get(p, '-')) for p in targets).encode('ascii')
    return total, ''.join('Y' if p in found else '-' for p in targets), hashlib.sha256(layout).hexdigest()


def cache_identities(data, arch, state):
    try:
        print('integrity', arch, verify_cache(data))
    except ValueError as error:
        print('integrity-incomplete', arch, error)
    cache = Cache(data, arch)
    for path in targets:
        if path.decode('ascii') not in cache.images:
            print('absent', arch, path.split(b'/')[-1])

    maps, count, start, total = struct.unpack_from('<4I', data, 16)
    ranges = [struct.unpack_from('<3Q', data, maps+32*i) for i in range(count)]
    for i in range(total):
        addr, off = struct.unpack_from('<Q16xI', data, start+32*i)
        path = data[off:data.find(b'\0', off, off+4096)]
        if path not in targets:
            continue
        try:
            locations = [(fileoff + addr - vm, fileoff + size)
                         for vm, size, fileoff in ranges if vm <= addr < vm+size]
            if len(locations) != 1:
                raise ValueError('ambiguous mapping')
            pos, limit = locations[0]
            magic, cpu, sub, kind, ncmds, size = struct.unpack_from('<6I', data, pos)
            if magic != {'x86_64': 0xfeedfacf, 'i386': 0xfeedface}[arch]:
                raise ValueError('image format')
            pos += 32 if arch == 'x86_64' else 28
            end = pos + size
            if end > min(limit, len(data)) or ncmds > size//8:
                raise ValueError('truncated commands')
            uuid = None
            for _ in range(ncmds):
                if pos+8 > end:
                    raise ValueError('missing command')
                cmd, length = struct.unpack_from('<II', data, pos)
                if length < 8 or pos+length > end:
                    raise ValueError('invalid command')
                if cmd == 0x1b:
                    if length != 24 or uuid:
                        raise ValueError('invalid UUID')
                    uuid = binascii.hexlify(data[pos+8:pos+24]).decode('ascii')
                pos += length
            if pos != end:
                raise ValueError('unexpected command length')
            name = str(path.split(b'/')[-1].decode('ascii'))
            print('image', arch, name, uuid or 'missing')
            # Only these five manifests. All measured ranges are in __TEXT,
            # whose file offset is zero on each original slice.
            counts = dict(base=0, result=0, other=0)
            with open('tests/patch/manifests/' + name + '.dpatch') as manifest:
                for line in manifest:
                    fields = line.split()
                    if fields[:2] != ['hunk', arch]:
                        continue
                    off = int(fields[2], 16)
                    if off in (0, 16):
                        continue
                    original, patched = map(binascii.unhexlify, fields[3:5])
                    position = cache.locate(str(path.decode("ascii")), str(uuid), off, len(original))
                    actual = data[position:position+len(original)]
                    counts['base' if actual == original else
                           'result' if actual == patched else 'other'] += 1
            print('coverage', arch, name, state, counts)
            if not counts[state] or counts['other'] or counts['result' if state == 'base' else 'base']:
                print('coverage-incomplete', arch, name, 'state mismatch')
        except (ValueError, KeyError, struct.error) as error:
            print('coverage-incomplete', arch, path.split(b'/')[-1], error)



def file_identities(state, root):
    for path in targets:
        name = path.split(b'/')[-1].decode('ascii')
        with open('tests/patch/manifests/' + name + '.dpatch', 'rb') as manifest:
            expected, = [line.split()[2] for line in manifest if line.startswith(state.encode('ascii') + b' sha256 ')]
        digest = hashlib.sha256()
        with open(root.encode('ascii') + path, 'rb') as f:
            for block in iter(lambda: f.read(1048576), b''):
                digest.update(block)
        print('file', name, digest.hexdigest(), state if
              digest.hexdigest().encode('ascii') == expected else 'different')


if __name__ == '__main__':
    state = sys.argv[1]
    root = sys.argv[2] if len(sys.argv) == 3 else ""
    file_identities(state, root)
    for arch in ('x86_64', 'i386'):
        with open(root + '/var/db/dyld/dyld_shared_cache_' + arch, 'rb') as f:
            data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
            try:
                print('layout', arch, *summary(data, arch))
                print('cache', arch, len(data), hashlib.sha256(data).hexdigest())
                disk = hashlib.sha256()
                for block in iter(lambda: f.read(1048576), b''):
                    disk.update(block)
                print('read-digest', arch, disk.hexdigest())
                if disk.hexdigest() != hashlib.sha256(data).hexdigest():
                    print('read-incomplete', arch, 'stream and mapping differ')
                try:
                    cache_identities(data, arch, state)
                except (ValueError, KeyError) as error:
                    print('coverage-incomplete', arch, error)
            finally:
                data.close()
