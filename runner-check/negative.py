"""Disposable 10.9 guest. Authoritative negative answers for two synthetic names on loopback."""
from __future__ import print_function
import signal
import socket
import struct
import sys

NAMES = (b"control.api-test.invalid", b"this-host-does-not-exist.api-test.invalid")

def answer(packet):
    if len(packet) < 17:
        return None
    ident, flags, questions, answers, authority, _ = struct.unpack("!6H", packet[:12])
    if flags & 0xf800 or questions != 1 or answers or authority:
        return None
    for index, name in enumerate(NAMES):
        wire = b"".join(struct.pack("B", len(label)) + label for label in name.split(b".")) + b"\0"
        end = 12 + len(wire)
        if packet[12:end].lower() != wire or len(packet) < end + 4:
            continue
        qtype, qclass = struct.unpack("!HH", packet[end:end+4])
        if qtype not in (1, 28) or qclass != 1:
            return None
        header = struct.pack("!6H", ident, 0x8403 | (flags & 0x0100), 1, 0, 0, 0)
        return index, header + packet[12:end+4]
    return None

if __name__ == "__main__":
    signal.alarm(430)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", 53053))
    print("negative_ready=1")
    sys.stdout.flush()
    while True:
        data, addr = sock.recvfrom(4096)
        reply = answer(data)
        if reply is not None:
            index, body = reply
            sock.sendto(body, addr)
            print(("control_nxdomain=1", "suite_nxdomain=1")[index])
            sys.stdout.flush()
