# platform: Mavericks system Python 2.7 or Python 3. Read only.
from __future__ import print_function
import hashlib
import mmap
import struct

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


if __name__ == '__main__':
    for arch in ('x86_64', 'i386'):
        with open('/var/db/dyld/dyld_shared_cache_' + arch, 'rb') as f:
            data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
            try:
                print('layout', arch, *summary(data, arch))
            finally:
                data.close()
