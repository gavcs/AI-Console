"""A sandbox box's virtual display: what starts it, and a screenshot of it.

A GUI program runs in a box as a background job (sandbox.start_job(display=True)): TigerVNC's Xvnc
gives it an X display, :1, and serves it as VNC on a Unix socket in the box, which the helper
relays out to a socket on this Mac (aiconsole-vm --socket-out). The program's card in the chat has
a VNC client on that socket (src/DisplayView.cpp); screenshot() here is one for the model.

Only VNC's plain parts are used: version 3.8, no authentication (the socket is only yours: 0600, in
a folder of yours), 32-bit true colour, raw pixels.
"""
from __future__ import annotations

import socket
import struct
import time
import zlib

GUEST_SOCKET = "/var/tmp/qwo-display.sock"   # on the box's own file system (its layer), which the relay reaches: not /tmp, a mount of its own
DISPLAY = ":1"
SIZE = (1280, 800)

# Window managers the screen starts by itself when the box has one (the first found): title bars,
# moving, resizing and stacking. Without one, windows stay where they open.
WINDOW_MANAGERS = ["openbox", "fluxbox", "icewm", "xfwm4", "twm"]

# The X server each system has it in (Xvnc), by package manager.
XVNC_PACKAGES = {
    "apt": ["tigervnc-standalone-server"],
    "apk": ["tigervnc"],
    "dnf": ["tigervnc-server-minimal"],
    "pacman": ["tigervnc"],
    "zypper": ["xorg-x11-Xvnc"],
}


def job_script(command: str) -> str:
    """The job's script: Xvnc on the box's socket, a window manager if the box has one, then
    `command` on its display. The job ends when the command does (the box with it)."""
    w, h = SIZE
    return (
        "command -v Xvnc >/dev/null 2>&1 || { echo 'QwO: Xvnc is not in this box: install TigerVNC "
        "first (install_tools)' >&2; exit 127; }\n"
        f"rm -f {GUEST_SOCKET}\n"
        f"Xvnc {DISPLAY} -geometry {w}x{h} -depth 24 -SecurityTypes None -rfbport -1 "
        f"-rfbunixpath {GUEST_SOCKET} -nolisten tcp -AlwaysShared -FrameRate 15 -desktop QwO >/tmp/qwo-xvnc.log 2>&1 &\n"
        "i=0\n"
        f"while [ ! -S {GUEST_SOCKET} ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done\n"
        f"[ -S {GUEST_SOCKET} ] || {{ echo 'QwO: the display did not start:' >&2; cat /tmp/qwo-xvnc.log >&2; exit 1; }}\n"
        f"export DISPLAY={DISPLAY}\n"
        f"for wm in {' '.join(WINDOW_MANAGERS)}; do\n"
        "  if command -v $wm >/dev/null 2>&1; then $wm >/tmp/qwo-wm.log 2>&1 & break; fi\n"
        "done\n"
        "command -v xsetroot >/dev/null 2>&1 && xsetroot -solid '#2a2a30' 2>/dev/null\n"
        f"{command}\n"
    )


class VNCError(Exception):
    pass


def _recv(s: socket.socket, n: int) -> bytes:
    data = bytearray()
    while len(data) < n:
        chunk = s.recv(n - len(data))
        if not chunk:
            raise VNCError("the display closed the connection")
        data += chunk
    return bytes(data)


def screenshot(path: str, timeout: float = 10.0) -> tuple[bytes, int, int]:
    """A PNG of the display served on the Unix socket `path`: (png, width, height)."""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect(path)
    except OSError as e:
        raise VNCError(f"can't reach the display ({e})") from e
    try:
        version = _recv(s, 12)
        if not version.startswith(b"RFB 003."):
            raise VNCError("that isn't a VNC display")
        s.sendall(b"RFB 003.008\n")
        n = _recv(s, 1)[0]
        if n == 0:
            length = struct.unpack(">I", _recv(s, 4))[0]
            raise VNCError(_recv(s, length).decode("utf-8", "replace"))
        types = _recv(s, n)
        if 1 not in types:
            raise VNCError("the display wants a password")
        s.sendall(b"\x01")
        if struct.unpack(">I", _recv(s, 4))[0] != 0:
            raise VNCError("the display refused the connection")
        s.sendall(b"\x01")                                   # ClientInit: shared
        w, h = struct.unpack(">HH", _recv(s, 4))
        _recv(s, 16)                                          # its pixel format
        _recv(s, struct.unpack(">I", _recv(s, 4))[0])         # its name
        # 32 bits a pixel, little-endian, 8 bits each of red, green, blue: B G R x in memory.
        s.sendall(struct.pack(">B3xBBBBHHHBBB3x", 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
        s.sendall(struct.pack(">BxHi", 2, 1, 0))             # SetEncodings: raw only
        s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, w, h))  # the whole screen
        pixels = bytearray(w * h * 4)
        # Xvnc can answer in more than one update (the cursor's corner first): read until every
        # row has come, asking for the whole screen again after each, for up to `timeout` seconds.
        rows = bytearray(h)
        cover: dict[int, list] = {}
        deadline = time.monotonic() + timeout
        while not all(rows):
            if time.monotonic() > deadline:
                break
            kind = _recv(s, 1)[0]
            if kind == 0:                                     # FramebufferUpdate
                _recv(s, 1)
                (rects,) = struct.unpack(">H", _recv(s, 2))
                for _ in range(rects):
                    x, y, rw, rh, enc = struct.unpack(">HHHHi", _recv(s, 12))
                    if enc == -223:                           # DesktopSize (not asked for; ignore)
                        continue
                    if enc != 0:
                        raise VNCError(f"the display sent encoding {enc}, not raw")
                    data = _recv(s, rw * rh * 4)
                    for row in range(rh):
                        start = ((y + row) * w + x) * 4
                        pixels[start:start + rw * 4] = data[row * rw * 4:(row + 1) * rw * 4]
                    if x == 0 and rw == w:
                        rows[y:y + rh] = b"\x01" * rh
                    else:
                        # (a part of rows: they count once the rest of them has come too)
                        for row in range(y, y + rh):
                            spans = cover.setdefault(row, [])
                            spans.append((x, x + rw))
                            spans.sort()
                            end = 0
                            for a, b in spans:
                                if a > end:
                                    break
                                end = max(end, b)
                            if end >= w:
                                rows[row] = 1
                if not all(rows):
                    s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, w, h))
            elif kind == 1:                                   # SetColourMapEntries
                _recv(s, 3)
                (count,) = struct.unpack(">H", _recv(s, 2))
                _recv(s, count * 6)
            elif kind == 2:                                   # Bell
                continue
            elif kind == 3:                                   # ServerCutText
                _recv(s, 3)
                _recv(s, struct.unpack(">I", _recv(s, 4))[0])
            else:
                raise VNCError(f"the display sent message {kind}")
    finally:
        s.close()
    return png(pixels, w, h), w, h


def png(bgrx: bytes, w: int, h: int) -> bytes:
    """A PNG from 32-bit B G R x pixels."""
    rows = bytearray()
    for y in range(h):
        line = bgrx[y * w * 4:(y + 1) * w * 4]
        rgb = bytearray(w * 3)
        rgb[0::3] = line[2::4]
        rgb[1::3] = line[1::4]
        rgb[2::3] = line[0::4]
        rows += b"\x00" + rgb

    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))
