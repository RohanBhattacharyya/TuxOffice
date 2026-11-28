#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""A WebSocket echo server for tests/winrt-websocket.c, standard library only.

usage: websocket-echo.py PORT

Answers each text message with "echo: MESSAGE header=X-Test", binary messages
with the same bytes reversed, and a close frame with a close frame of the
same status. Serves one connection at a time until killed."""
import base64
import hashlib
import socket
import struct
import sys

GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def read_exact(conn, n):
    data = b""
    while len(data) < n:
        chunk = conn.recv(n - len(data))
        if not chunk:
            raise ConnectionError("closed")
        data += chunk
    return data


def read_frame(conn):
    b0, b1 = read_exact(conn, 2)
    fin, opcode, length = b0 & 0x80, b0 & 0x0F, b1 & 0x7F
    if length == 126:
        length = struct.unpack(">H", read_exact(conn, 2))[0]
    elif length == 127:
        length = struct.unpack(">Q", read_exact(conn, 8))[0]
    mask = read_exact(conn, 4) if b1 & 0x80 else b"\0\0\0\0"
    data = bytearray(read_exact(conn, length))
    for i in range(length):
        data[i] ^= mask[i % 4]
    return bool(fin), opcode, bytes(data)


def send_frame(conn, opcode, data):
    header = bytes([0x80 | opcode])
    if len(data) < 126:
        header += bytes([len(data)])
    elif len(data) < 65536:
        header += bytes([126]) + struct.pack(">H", len(data))
    else:
        header += bytes([127]) + struct.pack(">Q", len(data))
    conn.sendall(header + data)


def serve(conn):
    request = b""
    while b"\r\n\r\n" not in request:
        request += conn.recv(4096)
    lines = request.decode("latin1").split("\r\n")
    headers = {k.strip().lower(): v.strip() for k, _, v in (l.partition(":") for l in lines[1:] if l)}
    accept = base64.b64encode(hashlib.sha1(headers["sec-websocket-key"].encode() + GUID).digest()).decode()
    response = ("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n")
    if "sec-websocket-protocol" in headers:
        response += f"Sec-WebSocket-Protocol: {headers['sec-websocket-protocol'].split(',')[0].strip()}\r\n"
    conn.sendall((response + "\r\n").encode())
    test_header = headers.get("x-test", "")

    message, message_opcode = b"", 0
    while True:
        fin, opcode, data = read_frame(conn)
        if opcode == 8:
            send_frame(conn, 8, data[:2])
            return
        if opcode == 9:
            send_frame(conn, 10, data)
            continue
        if opcode in (1, 2):
            message_opcode, message = opcode, data
        else:
            message += data
        if not fin:
            continue
        if message_opcode == 1:
            send_frame(conn, 1, f"echo: {message.decode()} header={test_header}".encode())
        else:
            send_frame(conn, 2, message[::-1])


def main():
    server = socket.socket()
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("127.0.0.1", int(sys.argv[1])))
    server.listen(1)
    print("listening", flush=True)
    while True:
        conn, _ = server.accept()
        try:
            serve(conn)
        except (ConnectionError, OSError):
            pass
        finally:
            conn.close()


if __name__ == "__main__":
    main()
