#!/usr/bin/env python3
"""Check a drawrec v1 log produced by a scripted drawclient run.

usage: logcheck.py log sent shotsdir
"""
import os
import struct
import sys


class Bad(Exception):
    pass


def parse_log(data):
    if len(data) < 16:
        raise Bad("file shorter than the header")
    if data[:8] != b"DRAWREC\n":
        raise Bad("bad magic")
    version, hlen = struct.unpack_from("<II", data, 8)
    if version != 1:
        raise Bad("version is %d, expected 1" % version)
    if hlen < 44:
        raise Bad("header length %d, expected at least 44" % hlen)
    if 16 + hlen > len(data):
        raise Bad("truncated header body")
    body = data[16:16 + hlen]
    wall = struct.unpack_from("<Q", body, 0)[0]
    r = struct.unpack_from("<4i", body, 8)
    clipr = struct.unpack_from("<4i", body, 24)
    chan = struct.unpack_from("<I", body, 40)[0]

    recs = []
    pos = 16 + hlen
    while pos < len(data):
        if len(data) - pos < 20:
            raise Bad("%d trailing bytes" % (len(data) - pos))
        length = struct.unpack_from("<I", data, pos)[0]
        typ = data[pos + 4:pos + 5]
        pad = data[pos + 5:pos + 8]
        client = struct.unpack_from("<I", data, pos + 8)[0]
        t = struct.unpack_from("<Q", data, pos + 12)[0]
        if pad != b"\0\0\0":
            raise Bad("record %d: nonzero pad" % len(recs))
        if length > 64 * 1024 * 1024:
            raise Bad("record %d: unreasonable length %d" % (len(recs), length))
        end = pos + 20 + length
        if end > len(data):
            raise Bad("record %d: payload runs past EOF" % len(recs))
        recs.append((typ, client, t, data[pos + 20:end]))
        pos = end
    return dict(wall=wall, r=r, clipr=clipr, chan=chan), recs


def parse_sent(data):
    out = []
    pos = 0
    while pos < len(data):
        if len(data) - pos < 4:
            raise Bad("sent file: %d trailing bytes" % (len(data) - pos))
        n = struct.unpack_from("<I", data, pos)[0]
        pos += 4
        if pos + n > len(data):
            raise Bad("sent file: buffer %d runs past EOF" % len(out))
        out.append(data[pos:pos + n])
        pos += n
    return out


results = []


def check(name, ok, detail=""):
    results.append(ok)
    if ok:
        print("PASS %s%s" % (name, (": " + detail) if detail else ""))
    else:
        print("FAIL %s%s" % (name, (": " + detail) if detail else ""))


def main(argv):
    if len(argv) != 4:
        print("usage: logcheck.py log sent shotsdir", file=sys.stderr)
        return 2
    logpath, sentpath, shotsdir = argv[1:]

    try:
        with open(logpath, "rb") as f:
            data = f.read()
        header, recs = parse_log(data)
    except (OSError, Bad) as e:
        print("FAIL log parses: %s" % e)
        print("FAIL all")
        return 1
    check("log parses", True,
          "%d records, %d bytes, no trailing bytes" % (len(recs), len(data)))

    check("header is the scripted size",
          header["r"] == (0, 0, 640, 480) and header["clipr"] == (0, 0, 640, 480),
          "r=%s clipr=%s" % (header["r"], header["clipr"]))

    idx = [i for i, rec in enumerate(recs)]
    firstd = next((i for i, rec in enumerate(recs) if rec[0] == b"D"), None)
    firstn = next((i for i, rec in enumerate(recs) if rec[0] == b"N"), None)
    lastx = next((i for i in reversed(idx) if recs[i][0] == b"X"), None)

    check("first record is S", bool(recs) and recs[0][0] == b"S",
          recs[0][0].decode("ascii", "replace") if recs else "empty log")

    check("N before first D",
          firstn is not None and firstd is not None and firstn < firstd,
          "N at %s, first D at %s" % (firstn, firstd))

    after = [recs[i][0] for i in idx if lastx is not None and i > lastx]
    check("X at the end",
          lastx is not None and all(t == b"M" for t in after),
          "last X at record %s, after it: %s" % (lastx, b"".join(after).decode("ascii", "replace")))

    try:
        sent = parse_sent(open(sentpath, "rb").read())
    except (OSError, Bad) as e:
        check("D payloads match sent buffers", False, str(e))
    else:
        ds = [rec[3] for rec in recs if rec[0] == b"D"]
        ok = len(ds) == len(sent) and all(a == b for a, b in zip(ds, sent))
        detail = "%d D records, %d sent buffers" % (len(ds), len(sent))
        if not ok:
            for i, (a, b) in enumerate(zip(ds, sent)):
                if a != b:
                    detail += "; first mismatch at buffer %d (%d vs %d bytes)" % (i, len(a), len(b))
                    break
        check("D payloads match sent buffers", ok, detail)

    pc = [i for i, rec in enumerate(recs) if rec[0] == b"P"]
    check("P records after the first D (console prints)",
          firstd is not None and any(i > firstd for i in pc),
          "%d P records" % len(pc))

    ss = [(i, rec) for i, rec in enumerate(recs) if rec[0] == b"S"]
    resize_ok = False
    if len(ss) >= 2:
        payload = ss[1][1][3]
        r = struct.unpack_from("<4i", payload, 0)
        c = struct.unpack_from("<I", payload, 32)[0]
        resize_ok = len(payload) == 36 and r == (0, 0, 800, 500) and c == header["chan"]
        detail = "second S r=%s chan=0x%08x, %d S records" % (r, c, len(ss))
    else:
        detail = "%d S records" % len(ss)
    check("second S resizes to 800x500", resize_ok, detail)

    try:
        files = sorted(n for n in os.listdir(shotsdir) if n.endswith(".ppm"))
    except OSError as e:
        check("one M per shot", False, str(e))
    else:
        labels = [rec[3].decode("utf-8", "replace") for rec in recs if rec[0] == b"M"]
        want = [os.path.join(shotsdir, n) for n in files]
        check("one M per shot", labels == want,
              "%d M records, %d shots: %s" % (len(labels), len(want), ", ".join(labels)))

    if all(results):
        print("PASS all")
        return 0
    print("FAIL all")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
