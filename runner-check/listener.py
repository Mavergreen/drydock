"""Linux runner. Listen only on host loopback for guest TCP and UDP controls."""
import os
from pathlib import Path
import secrets
import select
import signal
import socket

signal.alarm(3000)
nonce = secrets.token_hex(16).encode()
with socket.socket() as tcp, socket.socket(type=socket.SOCK_DGRAM) as udp:
    tcp.bind(("127.0.0.1", 0))
    udp.bind(tcp.getsockname())
    tcp.listen(4)
    Path("endpoint.new").write_text("%d %s\n" % (tcp.getsockname()[1], nonce.decode()))
    os.replace("endpoint.new", "endpoint")
    with open(os.environ["RUNNER_TEMP"] + "/receipts", "xb") as log:
        while True:
            for ready in select.select([tcp, udp], [], [])[0]:
                if ready == tcp:
                    conn, _ = tcp.accept()
                    with conn:
                        conn.settimeout(4)
                        message = conn.makefile("rb").readline(128)
                        conn.sendall(b"ok\n")
                    protocol = b"tcp"
                else:
                    message, addr = udp.recvfrom(128)
                    udp.sendto(b"ok\n", addr)
                    protocol = b"udp"
                phase = message[len(nonce)+1:].strip()
                if message != nonce + b" " + phase + b"\n" or phase not in (b"before", b"after"):
                    phase = b"unexpected"
                log.write(protocol + b" " + phase + b"\n")
                log.flush()
