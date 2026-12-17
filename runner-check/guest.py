"""Mac OS X 10.9.5 disposable CI guest only. No app or user data."""
from __future__ import print_function
import errno
import os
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
        if phase != "during" or not (isinstance(exc, socket.timeout) or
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
    return sp.check_output(["/usr/bin/security"] + list(args)).strip().strip(b'"')

def keychains(work):
    outside, inside = [os.path.join(work, name + ".keychain") for name in ("outside", "inside")]
    try:
        previous = security("default-keychain", "-d", "user")
    except sp.CalledProcessError as error:
        print("default_lookup_status=%d" % error.returncode)
        previous = None
    saved = [s.strip().strip(b'"') for s in security("list-keychains", "-d", "user").splitlines()]
    require(bool(saved), "saved_search_list")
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
    finally:
        if previous:
            security("default-keychain", "-d", "user", "-s", previous)
        security("list-keychains", "-d", "user", "-s", *saved)
        for path in created:
            security("delete-keychain", path)

def run():
    require(sys.argv[1:] == ["--disposable-ci"] and
            os.path.isfile("/usr/local/bin/guest-macosx-aqua") and
            sp.check_output(["sw_vers", "-productVersion"]).strip() == b"10.9.5" and
            sp.check_output(["launchctl", "managername"]).strip() == b"Aqua", "guest")
    signal.alarm(100)
    port, nonce = open("endpoint", "rb").read().split()
    pf = ["sudo", "-n", "/sbin/pfctl"]
    require(b"Status: Disabled" in sp.check_output(pf + ["-si"]), "pf_initially_disabled")
    require(reach(port, nonce, "before"), "host_before")
    sp.check_call(pf + ["-nf", "guest.pf"])
    sp.check_call(pf + ["-f", "guest.pf"])
    try:
        sp.check_call(pf + ["-e"])
        require(not reach(port, nonce, "during"), "host_blocked")
        sp.check_call(pf + ["-vvs", "rules"])
        work = tempfile.mkdtemp(dir="/private/tmp")
        try:
            output = sp.check_output([os.path.abspath("probe"), "--window-only"], cwd=work)
            print(output.decode("ascii"))
            for key in (b"loopback", b"own_window_onscreen", b"window_closed", b"observer_visible"):
                require(key + b"=1" in output.splitlines(), key.decode("ascii") + "_checked")
            keychains(work)
        finally:
            shutil.rmtree(work)
    finally:
        sp.check_call(pf + ["-d"])
    require(reach(port, nonce, "after"), "host_after")

if __name__ == "__main__":
    run()
