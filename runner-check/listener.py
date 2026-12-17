"""Linux runner only. Record the sequence observed from the disposable guest."""
import os
from pathlib import Path
import secrets
import signal
import socket

signal.alarm(3000)
nonce = secrets.token_hex(16).encode()
with socket.socket() as sock:
    sock.bind(("127.0.0.1", 0))
    sock.listen(4)
    Path("endpoint.new").write_text("%d %s\n" % (sock.getsockname()[1], nonce.decode()))
    os.replace("endpoint.new", "endpoint")
    with open(os.environ["RUNNER_TEMP"] + "/receipts", "xb") as evidence:
        for expected in (b"before", b"after"):
            conn, _ = sock.accept()
            with conn:
                conn.settimeout(4)
                message = conn.makefile("rb").readline(128)
                if message != nonce + b" " + expected + b"\n":
                    raise SystemExit("unexpected connection during diagnostic")
                evidence.write(expected + b"\n")
                evidence.flush()
                conn.sendall(b"ok\n")
