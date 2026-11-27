#!/usr/bin/env python3
"""Test devsrv/drawsrv over 9P2000.

The 9P client here is self-contained (standard library only).  The shell
wrapper starts the server, runs this, then quits the server and checks the
recording with drawreplay.
"""
import argparse
import os
import socket
import struct
import sys
import time

# 9P message types
Tversion, Rversion = 100, 101
Tauth, Rauth = 102, 103
Tattach, Rattach = 104, 105
Rerror = 107
Tflush, Rflush = 108, 109
Twalk, Rwalk = 110, 111
Topen, Ropen = 112, 113
Tcreate, Rcreate = 114, 115
Tread, Rread = 116, 117
Twrite, Rwrite = 118, 119
Tclunk, Rclunk = 120, 121
Tremove, Rremove = 122, 123
Tstat, Rstat = 124, 125
Twstat, Rwstat = 126, 127

NOFID = 0xFFFFFFFF
OREAD, OWRITE, ORDWR = 0, 1, 2
QTDIR = 0x80
MSIZE = 8192

TABLE = ["draw", "winname", "mouse", "cursor", "mousectl",
         "cons", "consctl", "snarf", "kbd", "label"]

failures = 0


def check(ok, name, detail=""):
    global failures
    if ok:
        print("PASS %s%s" % (name, (": " + detail) if detail else ""))
    else:
        print("FAIL %s%s" % (name, (": " + detail) if detail else ""))
        failures += 1


class NineError(Exception):
    pass


def s9(b):
    if isinstance(b, str):
        b = b.encode()
    return struct.pack("<H", len(b)) + b


def gstr(b, o):
    n = struct.unpack_from("<H", b, o)[0]
    o += 2
    if o + n > len(b):
        raise NineError("short string")
    return b[o:o + n], o + n


def gqid(b, o):
    if o + 13 > len(b):
        raise NineError("short qid")
    typ = b[o]
    vers = struct.unpack_from("<I", b, o + 1)[0]
    path = struct.unpack_from("<Q", b, o + 5)[0]
    return (typ, vers, path), o + 13


def gstat(b, o=0):
    if o + 2 > len(b):
        raise NineError("short stat")
    sz = struct.unpack_from("<H", b, o)[0]
    end = o + 2 + sz
    if end > len(b):
        raise NineError("short stat body")
    p = o + 2
    typ, dev = struct.unpack_from("<HI", b, p)
    p += 6
    qid, p = gqid(b, p)
    mode, atime, mtime = struct.unpack_from("<III", b, p)
    p += 12
    length = struct.unpack_from("<Q", b, p)[0]
    p += 8
    name, p = gstr(b, p)
    uid, p = gstr(b, p)
    gid, p = gstr(b, p)
    muid, p = gstr(b, p)
    return dict(qid=qid, mode=mode, length=length,
                name=name.decode("utf-8", "replace"),
                typ=typ, dev=dev), end


class Nine:
    def __init__(self, host, port):
        last = None
        for _ in range(100):
            try:
                self.s = socket.create_connection((host, port), timeout=15)
                break
            except OSError as e:
                last = e
                time.sleep(0.05)
        else:
            raise NineError("connect: %s" % last)
        self.tag = 1
        self.msize = MSIZE
        self.version()

    def _recv(self, n):
        out = b""
        while len(out) < n:
            d = self.s.recv(n - len(out))
            if not d:
                raise NineError("connection closed")
            out += d
        return out

    def rpc(self, typ, body=b""):
        tag = self.tag
        self.tag += 1
        if self.tag == 0xFFFF:
            self.tag = 1
        self.s.sendall(struct.pack("<IBH", 7 + len(body), typ, tag) + body)
        hdr = self._recv(4)
        size = struct.unpack("<I", hdr)[0]
        if size < 7 or size > 1024 * 1024:
            raise NineError("bad reply size %d" % size)
        rest = self._recv(size - 4)
        rtype = rest[0]
        rtag = struct.unpack_from("<H", rest, 1)[0]
        if rtag != tag:
            raise NineError("tag mismatch")
        if rtype == Rerror:
            msg, _ = gstr(rest, 3)
            raise NineError(msg.decode("utf-8", "replace"))
        return rtype, rest[3:]

    def version(self):
        typ, b = self.rpc(Tversion, struct.pack("<I", self.msize) + s9(b"9P2000"))
        msize = struct.unpack_from("<I", b, 0)[0]
        ver, _ = gstr(b, 4)
        if typ != Rversion or not ver.startswith(b"9P2000"):
            raise NineError("bad version reply")
        self.msize = min(msize, MSIZE)

    def auth(self):
        self.rpc(Tauth, struct.pack("<I", NOFID) + s9(b"none") + s9(b""))

    def attach(self, fid):
        typ, b = self.rpc(Tattach, struct.pack("<II", fid, NOFID) +
                          s9(b"none") + s9(b""))
        q, _ = gqid(b, 0)
        return q

    def walk(self, fid, newfid, names):
        body = struct.pack("<IIH", fid, newfid, len(names))
        for n in names:
            body += s9(n)
        typ, b = self.rpc(Twalk, body)
        nq = struct.unpack_from("<H", b, 0)[0]
        o = 2
        qids = []
        for _ in range(nq):
            q, o = gqid(b, o)
            qids.append(q)
        return qids

    def open(self, fid, mode):
        typ, b = self.rpc(Topen, struct.pack("<IB", fid, mode))
        q, o = gqid(b, 0)
        iounit = struct.unpack_from("<I", b, o)[0]
        return q, iounit

    def read(self, fid, off, count):
        typ, b = self.rpc(Tread, struct.pack("<IQI", fid, off, count))
        n = struct.unpack_from("<I", b, 0)[0]
        return b[4:4 + n]

    def write(self, fid, off, data):
        typ, b = self.rpc(Twrite, struct.pack("<IQI", fid, off, len(data)) + data)
        return struct.unpack_from("<I", b, 0)[0]

    def clunk(self, fid):
        self.rpc(Tclunk, struct.pack("<I", fid))

    def stat(self, fid):
        typ, b = self.rpc(Tstat, struct.pack("<I", fid))
        n = struct.unpack_from("<H", b, 0)[0]
        st, _ = gstat(b[2:2 + n], 0)
        return st

    def create(self, fid, name, perm, mode):
        self.rpc(Tcreate, struct.pack("<I", fid) + s9(name) +
                 struct.pack("<IB", perm, mode))

    def remove(self, fid):
        self.rpc(Tremove, struct.pack("<I", fid))

    def wstat(self, fid, statbytes):
        self.rpc(Twstat, struct.pack("<I", fid) +
                 struct.pack("<H", len(statbytes)) + statbytes)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def fifo(path, line):
    with open(path, "w") as f:
        f.write(line + "\n")


def waitshot(path):
    for _ in range(200):
        if os.path.exists(path):
            return True
        time.sleep(0.05)
    return False


def readppm(path):
    with open(path, "rb") as f:
        d = f.read()
    if not d.startswith(b"P6\n"):
        raise NineError("not a P6 PPM")
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]


def pixel(img, x, y):
    w, h, p = img
    o = (y * w + x) * 3
    return tuple(p[o:o + 3])


def rect(x0, y0, x1, y1):
    return struct.pack("<iiii", x0, y0, x1, y1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--ctl", required=True)
    ap.add_argument("--shots", required=True)
    args = ap.parse_args()

    os.makedirs(args.shots, exist_ok=True)

    try:
        n = Nine(args.host, args.port)
        check(True, "Tversion 9P2000")
    except (NineError, OSError) as e:
        check(False, "Tversion 9P2000", str(e))
        print("FAIL all")
        return 1

    try:
        n.auth()
        check(False, "Tauth rejected", "auth unexpectedly succeeded")
    except NineError as e:
        check("no authentication" in str(e), "Tauth rejected", str(e))

    try:
        root = n.attach(1)
        check(root[0] & QTDIR != 0, "Tattach root is a directory")
    except NineError as e:
        check(False, "Tattach root is a directory", str(e))
        print("FAIL all")
        return 1

    # ---- a. confinement -------------------------------------------------

    n.walk(1, 2, [])
    n.open(2, OREAD)
    listing = b""
    off = 0
    for _ in range(100):
        b = n.read(2, off, 4000)
        if not b:
            break
        listing += b
        off += len(b)
    n.clunk(2)

    names = []
    o = 0
    while o < len(listing):
        st, o = gstat(listing, o)
        names.append(st["name"])
    check(names == TABLE, "root lists exactly the table", ",".join(names))

    def trywalk(fid, names_):
        """None on Rerror, else the qids of a full or partial Rwalk.

        A partial walk does not create the newfid, so only a full walk is
        clunked here.
        """
        try:
            qs = n.walk(1, fid, names_)
        except NineError:
            return None
        if len(qs) == len(names_):
            try:
                n.clunk(fid)
            except NineError:
                pass
        return qs

    def qidof(fid, name):
        qs = n.walk(1, fid, [name])
        n.clunk(fid)
        return qs[0]

    qs = trywalk(100, ["."])
    check(qs == [root], "walk . stays at root", str(qs))
    qs = trywalk(101, [""])
    check(qs is None, "walk empty name fails")

    badnames = ["root", "xyz", "env", "net", "mnt", "dev", "bin", "srv",
                "proc", "fd", "tmp", "etc", "home"]
    for i, bad in enumerate([[".."], ["..", ".."]] +
                            [[x] for x in badnames] + [["a/b"]]):
        qs = trywalk(110 + i, bad)
        check(qs is None, "walk %s fails" % "/".join(bad), str(qs))

    # partial walks: Rwalk with the successful prefix, and no newfid
    drawq = qidof(160, "draw")
    consq = qidof(161, "cons")
    mouseq = qidof(162, "mouse")
    partials = [
        (["draw", "xyz"], [drawq]),
        (["draw", "..", ".."], [drawq, root]),
        (["draw", "..", "..", "root"], [drawq, root]),
        (["cons", "x"], [consq]),
        (["mouse", "x"], [mouseq]),
    ]
    for i, (walknames, want) in enumerate(partials):
        fid = 170 + i
        qs = trywalk(fid, walknames)
        label = "/".join(walknames)
        check(qs == want, "partial walk %s reports %d qid(s)" %
              (label, len(want)), str(qs))
        exists = True
        try:
            n.stat(fid)
        except NineError:
            exists = False
        if exists:
            n.clunk(fid)
        check(not exists, "partial walk %s created no fid" % label)

    qs = trywalk(140, ["draw", ".."])
    check(qs is not None and len(qs) == 2 and qs[1] == root,
          "draw/.. is the root qid", str(qs))
    qs = trywalk(141, ["cons", ".."])
    check(qs is not None and len(qs) == 2 and qs[1] == root,
          "cons/.. is the root qid", str(qs))

    statok = True
    detail = []
    for i, name in enumerate(TABLE):
        fid = 150 + i
        try:
            qs = n.walk(1, fid, [name])
            st = n.stat(fid)
            n.clunk(fid)
            if st["name"] != name or st["qid"] != qs[0]:
                statok = False
                detail.append("%s: stat %s/qid mismatch" % (name, st["name"]))
        except NineError as e:
            statok = False
            detail.append("%s: %s" % (name, e))
    check(statok, "every entry stats under its table name", "; ".join(detail))

    # the draw entry really is the kernel's directory
    try:
        n.walk(1, 3, ["draw"])
        n.open(3, OREAD)
        dl = b""
        off = 0
        for _ in range(100):
            b = n.read(3, off, 4000)
            if not b:
                break
            dl += b
            off += len(b)
        n.clunk(3)
        dnames = []
        o = 0
        while o < len(dl):
            st, o = gstat(dl, o)
            dnames.append(st["name"])
        check("new" in dnames, "draw through 9P lists new", ",".join(dnames))
    except NineError as e:
        check(False, "draw through 9P lists new", str(e))

    # the label is a small writable in-memory file
    try:
        n.walk(1, 4, ["label"])
        n.open(4, ORDWR)
        n.write(4, 0, b"winlabel")
        st = n.stat(4)
        d = n.read(4, 0, 64)
        n.clunk(4)
        check(st["length"] == 8 and d == b"winlabel",
              "label stores its text", "%d %r" % (st["length"], d))
    except NineError as e:
        check(False, "label stores its text", str(e))

    def expecterr(name, fn):
        try:
            fn()
            check(False, name, "unexpected success")
        except NineError as e:
            check(True, name, str(e))

    expecterr("Tcreate fails", lambda: n.create(1, "x", 0o644, 0))
    expecterr("Tremove fails", lambda: n.remove(1))
    expecterr("Twstat fails", lambda: n.wstat(1, b"\0\0\0\0"))

    # ---- b. drawing over 9P ---------------------------------------------

    datafid = None
    try:
        n.walk(1, 200, ["draw", "new"])
        n.open(200, ORDWR)
        info = n.read(200, 0, 200).decode("utf-8", "replace")
        f = info.split()
        cid = int(f[0])
        chan = f[2]
        n.walk(1, 201, ["draw", str(cid), "data"])
        n.open(201, ORDWR)
        datafid = 201

        def dw(msg):
            got = n.write(datafid, 0, msg)
            if got != len(msg):
                raise NineError("short draw write %d/%d" % (got, len(msg)))

        XRGB = 0x68081828
        GREY1 = 0x31
        ZP = struct.pack("<ii", 0, 0)
        big = rect(-0x3FFFFFF, -0x3FFFFFF, 0x3FFFFFF, 0x3FFFFFF)

        # 1x1 replicated red colour image 10 and white GREY1 mask 11
        dw(b"b" + struct.pack("<iiBIB", 10, 0, 0, XRGB, 1) +
           rect(0, 0, 1, 1) + rect(0, 0, 1, 1) + struct.pack("<I", 0xFF0000FF))
        dw(b"b" + struct.pack("<iiBIB", 11, 0, 0, GREY1, 1) +
           rect(0, 0, 1, 1) + rect(0, 0, 1, 1) + struct.pack("<I", 0xFFFFFFFF))
        dw(b"c" + struct.pack("<iB", 10, 1) + big)
        dw(b"c" + struct.pack("<iB", 11, 1) + big)
        # fill the screen image 0
        dw(b"d" + struct.pack("<iii", 0, 10, 11) +
           rect(50, 50, 150, 120) + ZP + ZP)
        dw(b"v")

        shot = os.path.join(args.shots, "shot-draw.ppm")
        fifo(args.ctl, "shot " + shot)
        check(waitshot(shot), "9P draw shot written")
        if os.path.exists(shot):
            img = readppm(shot)
            check(pixel(img, 100, 90) == (255, 0, 0),
                  "9P draw colour inside rectangle", str(pixel(img, 100, 90)))
            check(pixel(img, 400, 400) != (255, 0, 0),
                  "9P draw background outside rectangle", str(pixel(img, 400, 400)))
    except NineError as e:
        check(False, "9P drawing", str(e))
    finally:
        for fid in (201, 200):
            try:
                n.clunk(fid)
            except NineError:
                pass

    # ---- d. input over 9P -----------------------------------------------

    try:
        n.walk(1, 300, ["mouse"])
        n.open(300, OREAD)
        fifo(args.ctl, "mouse 10 20 1")
        d = n.read(300, 0, 64)
        parts = d.split()
        ok = (len(parts) >= 4 and parts[0] == b"m" and
              int(parts[1]) == 10 and int(parts[2]) == 20 and int(parts[3]) == 1)
        check(ok, "mouse over 9P", d.decode("utf-8", "replace").strip())
    except (NineError, ValueError) as e:
        check(False, "mouse over 9P", str(e))
    finally:
        try:
            n.clunk(300)
        except NineError:
            pass

    consctl = None
    try:
        n.walk(1, 301, ["consctl"])
        n.open(301, OWRITE)
        consctl = 301
        n.write(consctl, 0, b"rawon")
        n.walk(1, 302, ["cons"])
        n.open(302, OREAD)
        fifo(args.ctl, "key a")
        d = n.read(302, 0, 1)
        check(d == b"a", "key over cons/9P", repr(d))
    except NineError as e:
        check(False, "key over cons/9P", str(e))
    finally:
        for fid in (302, consctl):
            if fid is None:
                continue
            try:
                n.clunk(fid)
            except NineError:
                pass

    n.close()
    print("FAIL all" if failures else "PASS all")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
