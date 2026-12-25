#!/usr/bin/env python3
"""A stand-in for a box's virtual display (TigerVNC's Xvnc): a tiny VNC server on a Unix socket.

    fake_vnc.py SOCKET EVENTS [WIDTH HEIGHT]

Serves VNC 3.8 with no authentication. The screen is red above the middle and blue below. Every
key and pointer event a client sends is added to EVENTS as a JSON line ({"key": keysym, "down":
bool} or {"x", "y", "buttons"}). Runs until killed.
"""
import json
import os
import socket
import struct
import sys
import threading
import time

path, events = sys.argv[1], sys.argv[2]
W, H = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (64, 40)


def recv(c, n):
    data = b""
    while len(data) < n:
        chunk = c.recv(n - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data


def frame() -> bytes:
    red = struct.pack("<I", 0x00FF0000)
    blue = struct.pack("<I", 0x000000FF)
    return b"".join((red if y < H // 2 else blue) * W for y in range(H))


def note(obj):
    with open(events, "a") as f:
        f.write(json.dumps(obj) + "\n")


def serve(c):
    try:
        c.sendall(b"RFB 003.008\n")
        recv(c, 12)
        c.sendall(b"\x01\x01")                         # one security type: None
        if recv(c, 1) != b"\x01":
            return
        c.sendall(struct.pack(">I", 0))
        recv(c, 1)                                     # ClientInit
        name = b"fake"
        c.sendall(struct.pack(">HH", W, H) + struct.pack(">BBBBHHHBBB3x", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
                  + struct.pack(">I", len(name)) + name)
        sent_full = False
        sent_part = False
        while True:
            kind = recv(c, 1)[0]
            if kind == 0:
                recv(c, 19)
            elif kind == 2:
                (n,) = struct.unpack(">xH", recv(c, 3))
                recv(c, 4 * n)
            elif kind == 3:
                inc, x, y, w, h = struct.unpack(">BHHHH", recv(c, 9))
                if os.environ.get("FAKE_VNC_PARTIAL") and not sent_part:
                    # As Xvnc can: the cursor's corner first, the rest on the next request.
                    part = b"".join(frame()[y * W * 4:y * W * 4 + 16 * 4] for y in range(16))
                    c.sendall(struct.pack(">BxH", 0, 1) + struct.pack(">HHHHi", 0, 0, 16, 16, 0) + part)
                    sent_part = True
                elif not inc or not sent_full:
                    c.sendall(struct.pack(">BxH", 0, 1) + struct.pack(">HHHHi", 0, 0, W, H, 0) + frame())
                    sent_full = True
                else:
                    time.sleep(0.05)
                    c.sendall(struct.pack(">BxH", 0, 0))
            elif kind == 4:
                down, keysym = struct.unpack(">B2xI", recv(c, 7))
                note({"key": keysym, "down": bool(down)})
            elif kind == 5:
                buttons, x, y = struct.unpack(">BHH", recv(c, 5))
                note({"x": x, "y": y, "buttons": buttons})
            elif kind == 6:
                (n,) = struct.unpack(">3xI", recv(c, 7))
                recv(c, n)
            else:
                return
    except (EOFError, OSError):
        pass
    finally:
        c.close()


try:
    os.unlink(path)
except OSError:
    pass
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(path)
srv.listen(5)
while True:
    conn, _ = srv.accept()
    threading.Thread(target=serve, args=(conn,), daemon=True).start()
