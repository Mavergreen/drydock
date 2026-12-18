"""Synthetic login-domain checks for a disposable macOS 26 Actions job only."""
from contextlib import contextmanager
import os
from pathlib import Path
import platform
import re
import secrets
import subprocess
import tempfile


def _require(ok, label):
    if not ok:
        raise RuntimeError("keys_" + label)


def _hosted():
    required = dict(GITHUB_ACTIONS="true", CI="true", RUNNER_ENVIRONMENT="github-hosted",
                    RUNNER_OS="macOS", RUNNER_ARCH="ARM64")
    _require(all(os.environ.get(k) == v for k, v in required.items())
             and platform.system() == "Darwin" and platform.machine() == "arm64"
             and platform.mac_ver()[0].startswith("26.") and os.geteuid() != 0, "host")


def _security(command, *args, status=0):
    # Each query runs in a new child with the CI user's home and no Actions tokens.
    env = {k: os.environ[k] for k in ("HOME", "USER", "LOGNAME") if k in os.environ}
    env.update(PATH="/usr/bin:/bin:/usr/sbin:/sbin", LC_ALL="C")
    try:
        result = subprocess.run(["/usr/bin/security", command, *args], timeout=10, env=env,
                                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL)
    except (OSError, subprocess.TimeoutExpired):
        raise RuntimeError("keys_" + command) from None
    _require(result.returncode == status, command + "_status_" + str(result.returncode))
    return result.stdout.rstrip(b"\n")


def _paths(command):
    paths = []
    for line in _security(command, "-d", "user").splitlines():
        match = re.fullmatch(rb'\s*"(/[^"\\]+)"\s*', line)
        _require(match is not None, "path_format")
        paths.append(os.fsdecode(match[1]))
    return paths


def _snapshot():
    default = _paths("default-keychain")
    search = _paths("list-keychains")
    _require(len(default) == 1 and search, "snapshot")
    return default[0], search


def _scope(inside):
    default, search = _snapshot()
    _require(len(search) == 1 and os.path.samefile(default, inside)
             and os.path.samefile(search[0], inside), "scope")


def _restore(saved, created):
    default, search = saved
    ok = True
    actions = [("default-keychain", "-d", "user", "-s", default),
               ("list-keychains", "-d", "user", "-s", *search)]
    actions.extend(("delete-keychain", path) for path in reversed(created))
    for action in actions:
        try:
            _security(*action)
        except RuntimeError:
            ok = False
    _require(_snapshot() == saved and ok, "restore")
    print("keys_restored=1", flush=True)


@contextmanager
def temporary(work):
    """Yield with just the empty fixture keychain in the user's search list."""
    _hosted()
    saved = _snapshot()
    created = []
    marker = ("-s", "dev.fixture." + secrets.token_hex(16), "-a", "probe")
    password = secrets.token_hex(32)
    with tempfile.TemporaryDirectory(dir=work) as directory:
        try:
            for name in ("outside", "inside"):
                path = Path(directory).resolve() / (name + ".keychain")
                _security("create-keychain", "-p", password, str(path))
                candidates = [p for p in (path, Path(str(path) + "-db")) if p.is_file()]
                _require(len(candidates) == 1, "created_path")
                created.append(str(candidates[0]))
                _security("unlock-keychain", "-p", password, created[-1])
            outside, inside = created
            _security("list-keychains", "-d", "user", "-s", outside, inside)
            _security("add-generic-password", *marker, "-w", "outside", outside)
            lookup = ("find-generic-password", *marker, "-w")
            _require(_security(*lookup) == b"outside", "before")
            _security("default-keychain", "-d", "user", "-s", inside)
            _security("list-keychains", "-d", "user", "-s", inside)
            _scope(inside)
            _security(*lookup, status=44)
            print("keys_excluded=1", flush=True)
            _security("add-generic-password", *marker, "-w", "inside", inside)
            _require(_security(*lookup) == b"inside", "readback")
            _security("delete-generic-password", *marker, inside)
            _require(_security(*lookup, outside) == b"outside", "outside_preserved")
            _security("delete-generic-password", *marker, outside)
            _security(*lookup, status=44)
            print("keys_positive=1", flush=True)
            _scope(inside)
            print("keys_scoped=1", flush=True)
            yield
            _scope(inside)
        finally:
            _restore(saved, created)
