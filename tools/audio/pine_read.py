"""Minimal PCSX2 PINE client: read memory over TCP while the game runs.

    python pine_read.py ADDRESS WORDS [PORT]

PINE replies are a 4-byte length, then a status byte (0 = ok), then the data. Reads are 32-bit
words. The PINE server must be enabled (EnablePINE = true in PCSX2.ini) and the game must be
running when the client connects.
"""
import socket
import struct
import sys


def read32(sock, address):
    body = bytes([2]) + struct.pack("<I", address)  # MsgRead32
    sock.sendall(struct.pack("<I", 4 + len(body)) + body)
    header = b""
    while len(header) < 4:
        header += sock.recv(4 - len(header))
    size = struct.unpack("<I", header)[0]
    payload = b""
    while len(payload) < size - 4:
        payload += sock.recv(size - 4 - len(payload))
    if payload[0] != 0:
        raise RuntimeError(f"read failed at {address:#x}")
    return struct.unpack("<I", payload[1:5])[0]


def main():
    address = int(sys.argv[1], 0)
    words = int(sys.argv[2])
    port = int(sys.argv[3]) if len(sys.argv) > 3 else 28011
    sock = socket.create_connection(("127.0.0.1", port), timeout=5)
    values = [read32(sock, address + i * 4) for i in range(words)]
    sock.close()
    nonzero = [(i, v) for i, v in enumerate(values) if v]
    print(f"{address:#010x}: {words} words, {len(nonzero)} non-zero")
    for i, v in nonzero[:12]:
        print(f"  +{i * 4:#06x}: {v:#010x}")


if __name__ == "__main__":
    main()
