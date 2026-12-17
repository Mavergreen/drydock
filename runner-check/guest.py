"""Mac OS X 10.9.5 disposable CI guest only. Only the synthetic upstream suite."""
from __future__ import print_function
import errno
import glob
import base64
import json
import re
import os
import time
import shutil
import signal
import socket
import subprocess as sp
import sys
import tempfile
import uuid

def require(condition, label):
    print("%s=%d" % (label, bool(condition)))
    sys.stdout.flush()
    if not condition:
        raise RuntimeError(label)

def reach(port, nonce, phase):
    try:
        client = socket.create_connection(("10.0.2.2", int(port)), 3)
    except socket.error as exc:
        if phase not in ("during", "restricted") or not (isinstance(exc, socket.timeout) or
                exc.errno in (errno.EPERM, errno.EACCES, errno.ETIMEDOUT)):
            raise
        print("connect_failure=%s" % exc)
        return False
    try:
        client.sendall(nonce + b" " + phase.encode("ascii") + b"\n")
        require(client.makefile("rb").readline(10) == b"ok\n", phase + "_receipt")
        return True
    finally:
        client.close()

def security(*args):
    with open(os.devnull, "wb") as sink:
        try:
            return sp.check_output(["/usr/bin/security"] + list(args), stderr=sink).strip().strip(b'"')
        except sp.CalledProcessError as error:
            raise sp.CalledProcessError(error.returncode, args[0])

def keychains(work):
    outside, inside = [os.path.join(work, name + ".keychain") for name in ("outside", "inside")]
    try:
        previous = security("default-keychain", "-d", "user")
    except sp.CalledProcessError as error:
        print("default_lookup_status=%d" % error.returncode)
        previous = None
    saved = [s.strip().strip(b'"') for s in security("list-keychains", "-d", "user").splitlines()]
    print("prior_search_count=%d" % len(saved))
    password = uuid.uuid4().hex
    service = "test." + uuid.uuid4().hex
    marker = ["-s", service, "-a", "fixture"]
    created = []
    try:
        for path in (outside, inside):
            security("create-keychain", "-p", password, path)
            created.append(path)
            security("unlock-keychain", "-p", password, path)
        security("add-generic-password", "-w", "control", *(marker + [outside]))
        security("list-keychains", "-d", "user", "-s", outside, inside)
        security("find-generic-password", *marker)
        print("outside_visible_before=1")
        security("default-keychain", "-d", "user", "-s", inside)
        security("list-keychains", "-d", "user", "-s", inside)
        require(security("default-keychain", "-d", "user") == inside and
                security("list-keychains", "-d", "user") == inside, "single_temporary_default")
        with open(os.devnull, "wb") as sink:
            status = sp.call(["/usr/bin/security", "find-generic-password"] + marker,
                             stdout=sink, stderr=sink)
        require(status == 44, "outside_missing_from_default_lookup")
        security("add-generic-password", "-w", "inner", *marker)
        require(security("find-generic-password", "-w", *marker) == b"inner", "inside_readback")
        security("delete-generic-password", *marker)
        require(security("find-generic-password", "-w", *(marker + [outside])) == b"control",
                "outside_survives_default_delete")
        suite(work)
    finally:
        if previous:
            security("default-keychain", "-d", "user", "-s", previous)
        if saved:
            security("list-keychains", "-d", "user", "-s", *saved)
        for path in created:
            security("delete-keychain", path)

def network(phase):
    port, nonce = open("endpoint", "rb").read().split()
    allowed = phase in ("before", "after")
    require(reach(port, nonce, phase) == allowed, "tcp_" + phase)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(3)
    try:
        sock.sendto(nonce + b" " + phase.encode("ascii") + b"\n", ("10.0.2.2", int(port)))
        reply = sock.recv(8)
        require(allowed and reply == b"ok\n", "udp_" + phase)
    except socket.error as exc:
        if allowed or not (isinstance(exc, socket.timeout) or exc.errno in (errno.EPERM, errno.EACCES)):
            raise
        print("udp_blocked_" + phase + "=1")
    finally:
        sock.close()

def capture_crash(pid):
    pattern = re.compile(br"(?m)^Process:\s+APITest\s+\[" + str(pid).encode("ascii") + br"\]")
    for _ in range(30):
        for directory in ("~/Library/Logs/DiagnosticReports", "/Library/Logs/DiagnosticReports"):
            for filename in glob.glob(os.path.expanduser(directory) + "/APITest*.crash"):
                try:
                    with open(filename, "rb") as report:
                        data = report.read(4 * 1024 * 1024)
                except IOError:
                    continue
                if pattern.search(data) and b"Binary Images:" in data:
                    return data
        time.sleep(1)
    return b""

def collect():
    records = {}
    for key in ("stdout", "stderr", "status", "crash"):
        with open("results/" + key, "rb") as stream:
            records[key] = stream.read()
    print(json.dumps({key: base64.b64encode(data) for key, data in records.items()}))
    # A zero host status alone cannot establish success. Full validation stays private.
    lines = records["stdout"].splitlines()
    if (records["status"] != b"0\n" or lines.count(b"241/241 checks passed") != 1
            or any(line.startswith(b"   FAIL  ") for line in lines)):
        sys.exit(42)

def suite(work):
    source = os.path.abspath("source")
    node = os.path.join(source, "vendor/node")
    require(sp.check_output([node, "--version"]).strip() == b"v24.24.0", "node_version")
    dest = os.path.join(work, "APITest.app")
    require(not os.path.lexists(dest), "unused_destination")
    start = time.time()
    with open("results/stdout", "wb") as out, open("results/stderr", "wb") as err:
        child = sp.Popen(["/bin/bash", "tests/run.sh", dest], cwd=source, preexec_fn=os.setsid,
                         stdout=out, stderr=err, close_fds=True)
        try:
            while child.poll() is None and time.time() - start < 300:
                time.sleep(.25)
        finally:
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except OSError as exc:
                if exc.errno != errno.ESRCH:
                    raise
        rc = child.wait()
    with open("results/status", "w") as f:
        f.write("%d\n" % rc)
    print("suite_status=%d elapsed=%.1f" % (rc, time.time()-start))
    crash = capture_crash(child.pid) if rc < 0 else b""
    with open("results/crash", "wb") as report:
        report.write(crash)
    print("matched_crash_report=%d" % bool(crash))

def run():
    require(os.getuid() == 791 and os.environ["HOME"] == "/Users/suitecheck" and
            80 not in os.getgroups() and os.path.isfile("/usr/local/bin/guest-macosx-aqua") and
            sp.check_output(["sw_vers", "-productVersion"]).strip() == b"10.9.5" and
            sp.check_output(["launchctl", "managername"]).strip() == b"Aqua", "fresh_guest")
    signal.alarm(380)
    work = tempfile.mkdtemp(dir="/private/tmp")
    try:
        output = sp.check_output([os.path.abspath("probe"), "--window-only"], cwd=work)
        print(output.decode("ascii"))
        for key in (b"loopback", b"appkit_visible", b"window_closed", b"observer_visible"):
            require(key + b"=1" in output.splitlines(), key.decode("ascii") + "_checked")
        os.chdir("/Users/Shared/desktop-suite")
        keychains(work)
    finally:
        shutil.rmtree(work)

if __name__ == "__main__":
    if sys.argv[1:] == ["--disposable-ci"]:
        run()
    elif sys.argv[1:] == ["--collect"]:
        collect()
    elif sys.argv[1:] in ([phase] for phase in ("before", "during", "after", "restricted")):
        network(sys.argv[1])
    else:
        sys.exit(2)
