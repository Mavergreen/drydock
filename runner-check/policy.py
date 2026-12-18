"""Guest-only advisory policy queries against a single disposable marker."""
from __future__ import print_function
import ctypes as ct
import os
import select
import subprocess
import sys
import tempfile


def _open_error(path, flag):
    # No truncation or data transfer. Compare actual opens only in controls.
    try:
        fd = os.open(path, flag)
    except OSError as error:
        return error.errno
    os.close(fd)
    return 0


def _query(lib, path, pid):
    check = lib.sandbox_check
    check.argtypes = [ct.c_int, ct.c_char_p, ct.c_int]
    quiet = ct.c_int.in_dll(lib, 'SANDBOX_CHECK_NO_REPORT').value

    def ask(*args):
        ct.set_errno(0)
        rc = check(pid, *args)
        return [rc, ct.get_errno()]

    return dict(pid=pid, sandbox=ask(None, 0),
                read=ask(b'file-read-data', 1 | quiet, ct.c_char_p(path)),
                write=ask(b'file-write-data', 1 | quiet, ct.c_char_p(path)))


def _restricted(path):
    # Only this disposable child enters the built-in profile.
    lib = ct.CDLL(None, use_errno=True)
    profile = ct.c_char.in_dll(lib, 'kSBXProfilePureComputation')
    lib.sandbox_init.argtypes = [ct.c_char_p, ct.c_uint64, ct.c_void_p]
    ct.set_errno(0)
    rc = lib.sandbox_init(ct.byref(profile), 1, None)
    values = (rc, ct.get_errno(), _open_error(path, os.O_RDONLY),
              _open_error(path, os.O_WRONLY))
    # Python 2.7 byte formatting avoids loading codecs inside the restricted child.
    os.write(1, b'%d %d %d %d' % values)
    os.read(0, 1)


def _control(lib, path):
    child = subprocess.Popen(['/usr/bin/python2.7', '-B', '-S', os.path.abspath(__file__),
                              '--restricted', path], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, close_fds=True)
    try:
        if not select.select([child.stdout], [], [], 3)[0]:
            return {'error': 'control timeout'}
        rc, err, ro, wo = map(int, os.read(child.stdout.fileno(), 64).split())
        data = _query(lib, path, child.pid)
        if child.poll() is not None:
            return {'error': 'control exited'}
        data.update(init=[rc, err], readOpen=ro, writeOpen=wo)
        return data
    finally:
        child.stdin.close()
        child.stdout.close()
        if child.poll() is None:
            try:
                child.kill()
            except OSError:
                pass
        child.wait()


def sample(work, host_pid, processes):
    try:
        renderer, = [int(row.split()[0]) for row in processes
                     if row.split()[1:] == ['1', 'com.apple.WebKit.WebContent']]
        if not (1 < renderer < 2**31 and 1 < host_pid < 2**31 and
                len(set((renderer, host_pid, os.getpid()))) == 3):
            return {'error': 'process identity'}
        lib = ct.CDLL(None, use_errno=True)
        fd, path = tempfile.mkstemp(dir=work, prefix='policy-')
        os.close(fd)
        try:
            data = dict(marker=os.path.basename(path), readOpen=_open_error(path, os.O_RDONLY),
                        writeOpen=_open_error(path, os.O_WRONLY))
            data['observer'] = _query(lib, path, os.getpid())
            data['host'] = _query(lib, path, host_pid)
            data['renderer'] = _query(lib, path, renderer)
            try:
                data['control'] = _control(lib, path)
            except Exception as error:
                data['control'] = {'error': type(error).__name__}
            return data
        finally:
            os.unlink(path)
    except Exception as error:
        return {'error': type(error).__name__}


if __name__ == '__main__' and len(sys.argv) == 3 and sys.argv[1] == '--restricted':
    _restricted(sys.argv[2])
