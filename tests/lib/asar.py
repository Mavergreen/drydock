# platform: host-agnostic -- Python 2.7 and 3, since 10.9 has only the first.
# Written for tests: what is in an ASAR, down to an index that no packer would write.
import json, struct

def asar(files, data, raw_json=None, pad=True):
    """An ASAR: the size pickle, the header pickle holding the JSON index, then
    data. files is the index's "files" object, unless raw_json gives the whole
    index (for duplicate keys and escapes json.dumps will not write)."""
    j = (raw_json or json.dumps({'files': files}, separators=(',', ':'))).encode()
    payload = struct.pack('<I', len(j)) + j
    if pad:
        payload += b'\0' * (-len(payload) % 4)
    header = struct.pack('<I', len(payload)) + payload
    return struct.pack('<II', 4, len(header)) + header + data

class Blob:
    def __init__(self):
        self.b = b''
    def add(self, data, **extra):
        e = {'size': len(data), 'offset': str(len(self.b))}
        self.b += data
        e.update(extra)
        return e
