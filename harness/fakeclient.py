#!/usr/bin/env python3
"""A local 9P client used by the harness self-test.

It connects straight to devsrv/drawsrv (it mounts nothing), opens draw/new
and draw/N/data, opens mouse, and draws a coloured rectangle at each mouse
event.  A separate connection opens consctl rawon and cons; the key 'q'
prints quit and exits the process.  It prints "ready" once its files are
open.
"""

import os
import socket
import struct
import sys
import threading
import time

Tversion, Rversion = 100, 101
Tauth, Rauth = 102, 103
Tattach, Rattach = 104, 105
Rerror = 107
Twalk, Rwalk = 110, 111
Topen, Ropen = 112, 113
Tread, Rread = 116, 117
Twrite, Rwrite = 118, 119
Tclunk, Rclunk = 120, 121

NOFID = 0xFFFFFFFF
OREAD, OWRITE, ORDWR = 0, 1, 2
MSIZE = 8192


class P9Error(Exception):
    pass


def S(s):
    if isinstance(s, str):
        s = s.encode()
    return struct.pack("<H", len(s)) + s


class P9:
    def __init__(self, host, port):
        self.s = socket.create_connection((host, port), timeout=15)
        self.tag = 1
        self.msize = MSIZE
        self.version()

    def _recv(self, n):
        out = b""
        while len(out) < n:
            d = self.s.recv(n - len(out))
            if not d:
                raise P9Error("connection closed")
            out += d
        return out

    def rpc(self, typ, body=b""):
        tag = self.tag
        self.tag = (self.tag + 1) & 0xFFFF
        if self.tag == 0:
            self.tag = 1
        self.s.sendall(struct.pack("<IBH", 7 + len(body), typ, tag) + body)
        hdr = self._recv(7)
        size, rtyp, rtag = struct.unpack("<IBH", hdr)
        rest = self._recv(size - 7)
        if rtag != tag:
            raise P9Error("tag mismatch")
        if rtyp == Rerror:
            n = struct.unpack_from("<H", rest, 0)[0]
            raise P9Error(rest[2:2 + n].decode("utf-8", "replace"))
        return rtyp, rest

    def version(self):
        typ, b = self.rpc(Tversion, struct.pack("<I", self.msize) + S("9P2000"))
        self.msize = struct.unpack_from("<I", b, 0)[0]

    def attach(self, fid):
        self.rpc(Tattach, struct.pack("<II", fid, NOFID) + S("none") + S(""))

    def walk(self, fid, newfid, names):
        body = struct.pack("<IIH", fid, newfid, len(names))
        for n in names:
            body += S(n)
        self.rpc(Twalk, body)

    def open(self, fid, mode):
        self.rpc(Topen, struct.pack("<IB", fid, mode))

    def read(self, fid, off, count):
        typ, b = self.rpc(Tread, struct.pack("<IQI", fid, off, count))
        n = struct.unpack_from("<I", b, 0)[0]
        return b[4:4 + n]

    def write(self, fid, off, data):
        self.rpc(Twrite, struct.pack("<IQI", fid, off, len(data)) + data)

    def clunk(self, fid):
        try:
            self.rpc(Tclunk, struct.pack("<I", fid))
        except P9Error:
            pass

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def rect(x0, y0, x1, y1):
    return struct.pack("<iiii", x0, y0, x1, y1)


def main():
    if len(sys.argv) != 3:
        print("usage: fakeclient.py HOST PORT", file=sys.stderr)
        return 2
    host = sys.argv[1]
    port = int(sys.argv[2])

    # console connection: raw mode, wait for q
    cons = P9(host, port)
    cons.attach(1)
    cons.walk(1, 2, ["consctl"])
    cons.open(2, OWRITE)
    cons.write(2, 0, b"rawon")
    cons.walk(1, 3, ["cons"])
    cons.open(3, OREAD)

    # drawing connection
    p = P9(host, port)
    p.attach(1)
    p.walk(1, 2, ["draw", "new"])
    p.open(2, ORDWR)
    info = p.read(2, 0, 200).decode("utf-8", "replace").split()
    cid = int(info[0])
    p.walk(1, 3, ["draw", str(cid), "data"])
    p.open(3, ORDWR)

    XRGB = 0x68081828
    GREY1 = 0x31
    ZP = struct.pack("<ii", 0, 0)
    big = rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF)
    colours = {10: 0xFF0000FF, 11: 0x00FF00FF, 12: 0x0000FFFF, 13: 0x000000FF}

    def draw(msg):
        p.write(3, 0, msg)

    for id_, val in colours.items():
        draw(b"b" + struct.pack("<iiBIB", id_, 0, 0, XRGB, 1) +
             rect(0, 0, 1, 1) + rect(0, 0, 1, 1) + struct.pack("<I", val))
        draw(b"c" + struct.pack("<iB", id_, 1) + big)
    draw(b"b" + struct.pack("<iiBIB", 14, 0, 0, GREY1, 1) +
         rect(0, 0, 1, 1) + rect(0, 0, 1, 1) + struct.pack("<I", 0xFFFFFFFF))
    draw(b"c" + struct.pack("<iB", 14, 1) + big)

    p.walk(1, 20, ["mouse"])
    p.open(20, OREAD)

    print("ready", flush=True)

    def console():
        while True:
            try:
                d = cons.read(3, 0, 1)
            except P9Error:
                return
            if d == b"q":
                print("quit", flush=True)
                os._exit(0)

    threading.Thread(target=console, daemon=True).start()

    while True:
        try:
            d = p.read(20, 0, 64)
        except P9Error:
            return 1
        if not d or d[:1] != b"m":
            continue
        f = d.split()
        if len(f) < 4:
            continue
        x, y, b = int(f[1]), int(f[2]), int(f[3])
        if b & 1:
            col = 10
        elif b & 2:
            col = 11
        elif b & 4:
            col = 12
        else:
            col = 13
        try:
            draw(b"d" + struct.pack("<iii", 0, col, 14) +
                 rect(x - 25, y - 20, x + 25, y + 20) + ZP + ZP)
            draw(b"v")
        except P9Error:
            return 1


if __name__ == "__main__":
    sys.exit(main())
