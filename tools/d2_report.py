# platform: host-agnostic -- Python 3 standard library on macOS and Linux.
"""Check staged Mavericks files and paired caches against independent evidence."""
import argparse
import hashlib
import json
import os
import plistlib
from pathlib import Path
import stat
import sys
import threading
from xml.parsers.expat import ExpatError

sys.dont_write_bytecode = True
from d2_cache import Cache
from d2_files import expected_hunks, inspect_file
from d2_signature import verify_cache

TARGETS = ('/usr/lib/libxml2.2.dylib', '/usr/lib/libicucore.A.dylib',
           '/usr/lib/libxslt.1.dylib',
           '/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation',
           '/usr/lib/libarchive.2.dylib')
ARCHES = ('x86_64', 'i386')
ERRORS = (OSError, ValueError, TypeError, KeyError, AttributeError, OverflowError, RecursionError)


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), 'duplicate record key')
    return obj


def open_child(parent, name, flags):
    """Open one fixed path component relative to an already-open directory."""
    try:
        return os.open(name, flags, dir_fd=parent)
    except NotImplementedError:
        # Mavericks lacks openat. Keep O_NOFOLLOW on every component.
        pass

    require(threading.active_count() == 1 and
            threading.current_thread() is threading.main_thread(),
            'opening without dir_fd requires the single-threaded CLI')
    saved = os.open('.', os.O_RDONLY | os.O_DIRECTORY)
    child = None
    try:
        os.fchdir(parent)
        try:
            child = os.open(name, flags)
        finally:
            try:
                os.fchdir(saved)
            except OSError as e:
                if child is not None:
                    os.close(child)
                # Abort the report before resolving any more relative paths.
                raise RuntimeError('cannot restore working directory') from e
        return child
    finally:
        os.close(saved)


def read(root, path):
    """Open fixed names without following intermediate symlinks."""
    flags = os.O_RDONLY | os.O_NOFOLLOW
    fd = os.open(root, flags | os.O_DIRECTORY)
    try:
        *parents, name = path.lstrip('/').split('/')
        for part in parents:
            child = open_child(fd, part, flags | os.O_DIRECTORY)
            os.close(fd)
            fd = child
        with os.fdopen(open_child(fd, name, flags | os.O_NONBLOCK), 'rb') as f:
            require(stat.S_ISREG(os.fstat(f.fileno()).st_mode), 'expected regular file')
            return f.read()
    finally:
        os.close(fd)


def evidence(data, cache, arch, path, ref, file):
    offsets, uuid = ref['offsets'], ref['uuid']
    require(isinstance(offsets, dict) and isinstance(uuid, str) and
            len(uuid) == 32 and uuid != '0' * 32, 'invalid image record')
    hunks = [h for h in file['hunks'] if h['arch'] == arch and
             h['offset'] not in (0, 16)]  # exclude standalone signature command changes
    require(hunks and set(offsets) == {str(h['offset']) for h in hunks},
            'incomplete file to cache correspondence')
    checks = []
    ranges = []
    for h in hunks:
        relative = offsets[str(h['offset'])]
        require(type(relative) is int and relative >= 0, 'invalid image offset')
        size = len(h['original']) // 2
        try:
            pos = cache.locate(path, uuid, relative, size)
        except KeyError:
            return {'state': 'absent', 'reason': 'not in image table'}
        require(all(pos + size <= a or b <= pos for a, b in ranges),
                'overlapping image evidence')
        ranges.append((pos, pos + size))
        observed = data[pos:pos + size].hex()
        state = next((k for k in ('original', 'patched') if observed == h[k]), 'unresolved')
        checks.append(dict(slice_offset=h['offset'], image_offset=relative,
                           cache_offset=pos, size=size, state=state))
    states = {c['state'] for c in checks}
    state = ('unresolved' if 'unresolved' in states else
             'mixed' if len(states) > 1 else states.pop())
    return dict(uuid=uuid, state=state, checks=checks)


def inspect_cache(root, arch, ref, files, expected, report):
    # Preserved volumes have /var -> private/var. A staged export may
    # instead contain a real var directory. Never follow the alias.
    prefix = 'private/var' if (root / 'private/var').is_dir() else 'var'
    data = read(root, prefix + '/db/dyld/dyld_shared_cache_' + arch)
    report['sha256'] = sha(data)
    report['signature'] = dict(structure='unverified', pages='unverified',
                               trust='unverified', authenticity='unverified')
    report['signature'] = verify_cache(data)
    require(report['sha256'] == ref['sha256'], 'cache generation mismatch')
    report['external'] = {k: ref[k] for k in ('trust', 'authenticity')}
    require(all(v == 'approved' for v in report['external'].values()),
            'missing independent cache approval')
    require(set(ref['images']) == set(TARGETS), 'wrong image inventory')
    cache = Cache(data, arch)
    for path in TARGETS:
        try:
            require(path in files, 'no verified manifest')
            image = evidence(data, cache, arch, path, ref['images'][path], files[path])
        except ERRORS as e:
            image = dict(state='unresolved', reason=str(e))
        image['catalogue_edit'] = not (path == TARGETS[-1] and arch == 'i386')
        report['images'][path] = image
    return all(i['state'] == expected for i in report['images'].values())


def run(args, result):
    root = args.root.resolve(strict=True)
    require(not root.samefile('/') and not args.root.is_symlink(), 'use a separate staged tree')
    raw = args.record.read_bytes()
    result['record_sha256'] = sha(raw)
    require(result['record_sha256'] == args.record_sha256, 'record digest mismatch')
    record = json.loads(raw, object_pairs_hook=unique)
    result.update(build=record['build'], provenance=record['provenance'],
                  generation=record['generation'])
    require(record['build'] == '13F1911' and all(
        isinstance(record[k], str) and record[k].strip()
        for k in ('generation', 'provenance')), 'unknown baseline')
    require(tuple(r['path'] for r in record['files']) == TARGETS and
            set(record['caches']) == set(ARCHES), 'wrong files, order or cache pair')
    ok = True
    expectations = {}
    for item in record['files']:
        path = item['path']
        try:
            manifest = read(args.manifests, Path(path).name + '.dpatch')
            require(sha(manifest) == item['manifest'], 'manifest digest mismatch')
            expectations[path] = dict(hunks=expected_hunks(manifest, path))
            try:
                file = inspect_file(read(root, path), manifest, path)
            except FileNotFoundError:
                file = dict(state='absent', reason='missing staged file')
            file['manifest'] = item['manifest']
        except ERRORS as e:
            file = dict(state='unresolved', reason=str(e))
        result['files'][path] = file
        ok &= file['state'] == args.expect
    for arch in ARCHES:
        report = result['caches'][arch] = {'images': {}}
        try:
            ok &= inspect_cache(root, arch, record['caches'][arch],
                                expectations, args.expect, report)
        except ERRORS as e:
            report['reason'] = str(e)
            for path in TARGETS:
                report['images'][path] = dict(state='unresolved', reason=str(e))
            ok = False
    for file in result['files'].values():
        for h in file.get('hunks', []):
            h['size'] = len(h.pop('original')) // 2
            h.pop('patched')
    if args.safari:
        fw = 'System/Library/PrivateFrameworks/Safari.framework/Versions/A/'
        safari = result['safari']
        data = read(root, fw + 'Safari')
        safari.update(sha256=sha(data), signature='unverified', version='unknown',
                      arch='x86_64' if data.startswith(bytes.fromhex('cffaedfe07000001'))
                      else 'unknown')
        try:
            info = plistlib.loads(read(root, fw + 'Resources/Info.plist'))
            safari['version'] = str(info.get('CFBundleVersion', 'unknown'))
        except (plistlib.InvalidFileException, ExpatError, OSError, ValueError):
            pass
        return False
    return ok


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--record', type=Path, required=True)
    parser.add_argument('--record-sha256', required=True)
    parser.add_argument('--expect', choices=('original', 'patched'), required=True)
    parser.add_argument('--manifests', type=Path, default=Path(__file__).resolve().parents[1] /
                        'tests/patch/manifests')
    parser.add_argument('--safari', action='store_true',
                        help='also inventory Safari (always unsupported, exits 1)')
    args = parser.parse_args()
    result = dict(passed=False, expected=args.expect, files={}, caches={},
                  runtime='pending', rebuild_order='pending', effectiveness='unverified',
                  safari=dict(state='unsupported', reason='no approved Safari build'))
    try:
        result['passed'] = run(args, result)
    except ERRORS as e:
        result['reason'] = str(e)
    print(json.dumps(result, indent=2))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    sys.exit(main())
