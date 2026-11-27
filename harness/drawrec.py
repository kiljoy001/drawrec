#!/usr/bin/env python3
"""Test harness for drawrec's headless draw terminal.

This module starts devsrv/drawsrv, drives gui-null's control FIFO, takes
screenshots, checks that a recording replays to byte-identical stills, and
makes videos.  It also knows how to mount the server from a 9front target
(rc commands) and how to run programs on such a target through a vtfs 9P
terminal server.

Only the Python standard library is used.
"""

import errno
import glob
import os
import re
import select
import socket
import stat
import subprocess
import sys
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DRAWSRV = os.path.join(REPO, "devsrv", "drawsrv")
DRAWREPLAY = os.path.join(REPO, "replay", "drawreplay")
MKVIDEO = os.path.join(REPO, "replay", "mkvideo")
FAKECLIENT = os.path.join(REPO, "harness", "fakeclient.py")

WILDCARD = {"", "*", "0.0.0.0", "::", "any"}


def _split_addr(addr):
    """Split HOST:PORT or HOST!PORT into (host, port)."""
    if addr.startswith("["):
        host, rest = addr[1:].split("]", 1)
        port = rest.lstrip(":!")
        return host, int(port)
    b = addr.rfind("!")
    c = addr.rfind(":")
    i = max(b, c)
    if i < 0:
        raise ValueError("address must be HOST:PORT: %r" % addr)
    return addr[:i], int(addr[i + 1:])


def _fmt_addr(host, port):
    if ":" in host:
        return "[%s]:%d" % (host, port)
    return "%s:%d" % (host, port)


def _connect_host(host):
    return "127.0.0.1" if host in WILDCARD else host


def _tail(path, n=20):
    try:
        with open(path, "r", errors="replace") as f:
            lines = f.read().splitlines()
        return "\n".join(lines[-n:])
    except OSError:
        return ""


class Server:
    """A running devsrv/drawsrv with its control FIFO and recording.

    Server(workdir, addr="127.0.0.1:0", size="1024x768", record=True).
    start() picks a free port if the address port is 0 and waits until the
    TCP port accepts and workdir/ctl exists.  The server's output goes to
    workdir/drawsrv.log; DRAWREC=workdir/log when record is true.
    """

    def __init__(self, workdir, addr="127.0.0.1:0", size="1024x768", record=True,
                 chan=None):
        self.workdir = os.path.abspath(workdir)
        self.host, self.port = _split_addr(addr)
        self.size = size
        self.chan = chan	# screen channel, e.g. "x8r8g8b8" or "m8"; None: default
        self.record = record
        self.ctl = os.path.join(self.workdir, "ctl")
        self.logpath = os.path.join(self.workdir, "log")
        self.shotsdir = os.path.join(self.workdir, "shots")
        self.serverlog = os.path.join(self.workdir, "drawsrv.log")
        self.proc = None
        self._logf = None
        self._lastsync = None

    # -- lifecycle -----------------------------------------------------

    def start(self, timeout=15.0):
        """Start drawsrv and wait for its port and control FIFO."""
        os.makedirs(self.workdir, exist_ok=True)
        os.makedirs(self.shotsdir, exist_ok=True)
        if self.port == 0:
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.bind((self.host, 0))
            self.port = s.getsockname()[1]
            s.close()

        env = os.environ.copy()
        env["DRAWNULL_SIZE"] = self.size
        env["DRAWNULL_CTL"] = self.ctl
        env.pop("DRAWNULL_CHAN", None)
        if self.chan:
            env["DRAWNULL_CHAN"] = self.chan
        if self.record:
            env["DRAWREC"] = self.logpath
        else:
            env.pop("DRAWREC", None)

        cmd = [DRAWSRV]
        if self.host in WILDCARD:
            cmd.append("-A")
        cmd += ["-v", "-a", _fmt_addr(self.host, self.port)]
        self._logf = open(self.serverlog, "wb")
        self.proc = subprocess.Popen(cmd, cwd=self.workdir, env=env,
                                     stdout=self._logf, stderr=subprocess.STDOUT)

        deadline = time.monotonic() + timeout
        ctlok = False
        portok = False
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError("drawsrv exited: %s\n%s" %
                                   (self.proc.returncode, _tail(self.serverlog)))
            if not ctlok:
                try:
                    ctlok = stat.S_ISFIFO(os.stat(self.ctl).st_mode)
                except OSError:
                    ctlok = False
            if ctlok and not portok:
                try:
                    s = socket.create_connection((_connect_host(self.host),
                                                  self.port), timeout=0.2)
                    s.close()
                    portok = True
                except OSError:
                    portok = False
            if ctlok and portok:
                break
            time.sleep(0.02)
        if not (ctlok and portok):
            raise RuntimeError("drawsrv did not start (ctl=%s port=%s)\n%s" %
                               (ctlok, portok, _tail(self.serverlog)))
        self.sync()
        return self

    def quit(self, timeout=10.0):
        """Quit through the FIFO, wait, and kill only our own pid if stuck."""
        if self.proc is None:
            return
        if self.proc.poll() is None:
            try:
                self._fifo("quit")
            except OSError:
                pass
            try:
                self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        if self._logf is not None:
            self._logf.close()
            self._logf = None
        self.proc = None

    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def __enter__(self):
        return self.start()

    def __exit__(self, *exc):
        self.quit()
        return False

    # -- control FIFO --------------------------------------------------

    def _fifo(self, line, timeout=5.0):
        data = (line.rstrip("\n") + "\n").encode()
        deadline = time.monotonic() + timeout
        while True:
            try:
                fd = os.open(self.ctl, os.O_WRONLY | os.O_NONBLOCK)
            except OSError as e:
                if e.errno in (errno.ENXIO, errno.ENOENT) and \
                   time.monotonic() < deadline:
                    time.sleep(0.02)
                    continue
                raise
            try:
                while data:
                    n = os.write(fd, data)
                    data = data[n:]
            finally:
                os.close(fd)
            return

    def mouse(self, x, y, buttons):
        """Move/click: `mouse X Y BUTTONS` (button bits 1/2/4)."""
        self._fifo("mouse %d %d %d" % (int(x), int(y), int(buttons)))

    def key(self, rune_or_str):
        """Type one rune: an int becomes `key 0x..`, a one-char str is sent."""
        if isinstance(rune_or_str, int):
            self._fifo("key 0x%x" % rune_or_str)
        elif isinstance(rune_or_str, str) and len(rune_or_str) == 1:
            self._fifo("key " + rune_or_str)
        else:
            raise ValueError("key expects one rune or one character")

    def keyname(self, name):
        self._fifo("keyname " + name)

    def resize(self, w, h):
        self._fifo("resize %d %d" % (int(w), int(h)))

    def mark(self, label):
        """Record an 'M' mark with this label (no spaces)."""
        self._fifo("mark " + label)

    def shot(self, name, timeout=10.0):
        """Take a still into workdir/shots/NAME.ppm and wait for it."""
        if not name.endswith(".ppm"):
            name += ".ppm"
        path = os.path.join(self.shotsdir, name)
        self._fifo("shot " + path)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if os.path.exists(path):
                return path
            time.sleep(0.02)
        raise TimeoutError("shot did not appear: %s" % path)

    def label(self):
        """Last window label drawsrv reported under -v, or None."""
        try:
            with open(self.serverlog, "r", errors="replace") as f:
                text = f.read()
        except OSError:
            return None
        m = re.findall(r'drawsrv: label = "(.*)"', text)
        return m[-1] if m else None

    def _syncstat(self):
        try:
            st = os.stat(self.ctl + ".sync")
            return (st.st_ino, st.st_mtime_ns, st.st_size)
        except OSError:
            return None

    def sync(self, timeout=5.0):
        """Flush the recorder and return (nullflushes, log bytes).

        Sends "sync" on the control FIFO; gui-null flushes the recorder and
        atomically writes "sync FLUSHES BYTES" to workdir/ctl.sync.  The
        reply file is replaced every time, so its identity (inode, mtime,
        size) detects a new reply even when both numbers are unchanged.
        """
        path = self.ctl + ".sync"
        old = self._syncstat()
        self._fifo("sync")
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            key = self._syncstat()
            if key is not None and key != old:
                with open(path, "r") as f:
                    line = f.read().strip()
                parts = line.split()
                if len(parts) != 3 or parts[0] != "sync":
                    raise RuntimeError("bad sync reply: %r" % line)
                val = (int(parts[1]), int(parts[2]))
                self._lastsync = val
                return val
            time.sleep(0.01)
        raise TimeoutError("sync reply did not appear: %s" % path)


def wait_for_draw(server, timeout=10.0, quiet=0.5, require_change=True):
    """Wait until the screen has settled after input.

    Polls Server.sync(), which flushes the recorder and reports the current
    flush counter (nullflushes) and log size.  The baseline is the last
    count observed by sync -- Server.start() takes one, and every wait
    updates it -- so a draw that landed just before this call is not
    missed.  Returns once the count has changed and then stayed unchanged
    for `quiet` seconds; raises TimeoutError if nothing changed within
    `timeout`.  With require_change=False, input that draws nothing is
    allowed: it returns once the count has been unchanged for `quiet`
    seconds, changed or not.
    """
    base = server._lastsync[0] if server._lastsync is not None else None
    start = time.monotonic()
    changed = False
    stable = start
    while time.monotonic() - start < timeout:
        flushes, _ = server.sync()
        now = time.monotonic()
        if base is None:
            base = flushes
            stable = now
        elif flushes != base:
            base = flushes
            changed = True
            stable = now
        elif (changed or not require_change) and now - stable >= quiet:
            return
        time.sleep(0.02)
    raise TimeoutError("screen did not settle within %.1fs" % timeout)


def replay_marks(server_or_logpath, outdir):
    """Run drawreplay -m on a server's log (or a log path); return stills."""
    log = getattr(server_or_logpath, "logpath", server_or_logpath)
    os.makedirs(outdir, exist_ok=True)
    subprocess.run([DRAWREPLAY, "-m", outdir, str(log)], check=True, cwd=REPO)
    return sorted(glob.glob(os.path.join(outdir, "*.ppm")))


def verify_exact(server, raise_on_mismatch=True):
    """Replay the log and byte-compare every live shot with its mark still.

    Returns a list of (shot name, identical).  The server should be quit
    first so the recorder has flushed and closed the log.  With
    raise_on_mismatch, a mismatch or a missing replayed still raises
    RuntimeError.
    """
    if not server.record:
        raise RuntimeError("server was started with record=False")
    outdir = os.path.join(server.workdir, "exact")
    replay_marks(server, outdir)
    results = []
    for shot in sorted(glob.glob(os.path.join(server.shotsdir, "*.ppm"))):
        name = os.path.basename(shot)
        rep = os.path.join(outdir, name)
        identical = False
        if os.path.exists(rep):
            with open(shot, "rb") as a, open(rep, "rb") as b:
                identical = a.read() == b.read()
        results.append((name, identical))
    if raise_on_mismatch:
        bad = [n for n, ok in results if not ok]
        if bad or not results:
            raise RuntimeError("replay differs or is missing: %s" %
                               (", ".join(bad) if bad else "no shots"))
    return results


def video(logpath, outbase, fps=30):
    """Run replay/mkvideo; return (mp4 path, gif path)."""
    if logpath is not None and not isinstance(logpath, str):
        logpath = logpath.logpath
    subprocess.run([MKVIDEO, "-r", str(fps), str(logpath), outbase],
                   check=True, cwd=REPO)
    mp4 = outbase + ".mp4"
    gif = outbase + ".gif"
    if not (os.path.exists(mp4) and os.path.exists(gif)):
        raise RuntimeError("mkvideo did not create %s and %s" % (mp4, gif))
    return mp4, gif


# -- PPM helpers -------------------------------------------------------

def read_ppm(path):
    """Return (width, height, pixel bytes) for a binary PPM P6 file."""
    with open(path, "rb") as f:
        data = f.read()
    if not data.startswith(b"P6"):
        raise ValueError("not a P6 PPM: %s" % path)
    i = 2
    vals = []
    while len(vals) < 3:
        while i < len(data) and data[i:i+1].isspace():
            i += 1
        if data[i:i+1] == b"#":
            while i < len(data) and data[i:i+1] not in (b"\n", b"\r"):
                i += 1
            continue
        if i >= len(data):
            raise ValueError("short PPM header")
        j = i
        while j < len(data) and not data[j:j+1].isspace():
            j += 1
        vals.append(int(data[i:j]))
        i = j
    w, h, _maxval = vals
    if i < len(data) and data[i:i+1].isspace():
        i += 1
    pix = data[i:]
    if len(pix) < w * h * 3:
        raise ValueError("short PPM data: %s" % path)
    return w, h, pix[:w * h * 3]


def _ppm(p):
    return read_ppm(p) if isinstance(p, str) else p


def pixel(ppm, x, y):
    """Return the (r, g, b) tuple at x,y."""
    w, h, pix = _ppm(ppm)
    if not (0 <= x < w and 0 <= y < h):
        raise ValueError("pixel out of range")
    o = (y * w + x) * 3
    return tuple(pix[o:o+3])


def compare_ppm(a, b, tolerance=0, diff_path=None):
    """Count differing pixels between two PPMs (paths or read_ppm tuples).

    A pixel differs if any channel differs by more than tolerance.  If
    diff_path is given, write a PPM of the same size with differing pixels
    red and equal pixels black.
    """
    wa, ha, pa = _ppm(a)
    wb, hb, pb = _ppm(b)
    if (wa, ha) != (wb, hb):
        raise ValueError("PPM sizes differ: %dx%d vs %dx%d" % (wa, ha, wb, hb))
    count = 0
    if diff_path is not None:
        diff = bytearray(wa * ha * 3)
    for i in range(0, wa * ha * 3, 3):
        d = (abs(pa[i] - pb[i]) > tolerance or
             abs(pa[i+1] - pb[i+1]) > tolerance or
             abs(pa[i+2] - pb[i+2]) > tolerance)
        if d:
            count += 1
            if diff_path is not None:
                diff[i] = 255
    if diff_path is not None:
        with open(diff_path, "wb") as f:
            f.write(("P6\n%d %d\n255\n" % (wa, ha)).encode())
            f.write(diff)
    return count


# -- 9front rc recipes -------------------------------------------------

def mount_rc(host, port, mnt):
    """rc lines that mount a drawsrv on a 9front target at mnt.

    The first line is `rfork n`: mounting in the session's own namespace
    keeps it out of any namespace the target might share with other
    sessions.  `srv -n` disables authentication, `-q` suppresses the
    /srv-file-exists complaint, and `-m` makes srv mount the service
    (without -m it only posts /srv/drawrec.$pid).  With both a service name
    and mtpt, the third argument is the mount point, per srv(4).  The /srv
    name uses $pid (rc's own pid); the /srv file can be removed after the
    mount because the mount holds the connection.
    """
    return [
        "rfork n",
        "mkdir -p %s" % mnt,
        "srv -nqm tcp!%s!%d drawrec.$pid %s" % (host, int(port), mnt),
        "rm -f /srv/drawrec.$pid",
    ]


def run_rc(mnt, program, font=None, errfile=None):
    """rc lines that run PROGRAM in its own namespace with drawsrv's /dev.

    Two lines are needed: the background command, then the assignment that
    captures the background process id in drawrecpid.  Do not use $pid:
    that is rc's own variable (the shell's pid).  bind -b puts the mounted
    devices at the front of the union /dev, leaving the caller's /dev
    alone.  font, if given, sets $font for the program only; otherwise $font
    is cleared so libdraw uses its built-in font, as a target's own $font
    can name subfonts its file system does not have (vm5's live CD names
    vga.0000-007F where the files are vga.0000_007f), and libdraw then
    skips every rune without an error.  errfile, if given, receives the
    program's standard error.
    """
    setfont = "font=%s; " % font if font else "font=(); "
    redir = " >[2]%s" % errfile if errfile else ""
    return [
        "@{rfork n; bind -b %s /dev; %sexec %s%s} &" % (mnt, setfont, program, redir),
        "drawrecpid=$apid",
    ]


def cleanup_rc(mnt, pidvar="drawrecpid"):
    """rc lines that kill the program and unmount the mnt.

    pidvar is the variable name (without $) set by run_rc.
    """
    return [
        "echo kill >/proc/$%s/ctl" % pidvar,
        "unmount %s" % mnt,
    ]


# -- vtfs target -------------------------------------------------------

class VtfsTarget:
    """A 9front target reached through a vtfs 9P terminal server.

    VtfsTarget(conn="host:port", token_file=path, vtfs_repo=path) imports
    p9client from vtfs_repo at runtime.  open() clones one session (never
    session 1 or any session it did not clone); run() executes one rc line
    and returns (output, status) where an empty status is success; close()
    frees only that session.
    """

    def __init__(self, conn, token_file, vtfs_repo):
        self.conn = conn
        self.token_file = token_file
        self.vtfs_repo = vtfs_repo
        self.p = None
        self.session = None

    def open(self, timeout=30):
        host, port = _split_addr(self.conn)
        with open(self.token_file, "r") as f:
            token = f.read().strip()
        sys.path.insert(0, str(self.vtfs_repo))
        try:
            from p9client import P9
        finally:
            pass
        self.p = P9(host=host, port=port, aname=token)
        words = self.p.readfile("/clone").decode("utf-8", "replace").split()
        if not words or not words[0].isdigit():
            raise RuntimeError("vtfs /clone did not return a session")
        if words[0] == "1":
            # session 1 belongs to the machine's owner; never use or free it
            self.p.close()
            self.p = None
            raise RuntimeError("vtfs /clone returned session 1; refusing it")
        self.session = words[0]
        return self

    def _status(self):
        raw = self.p.readfile("/%s/status" % self.session)
        raw = raw.decode("utf-8", "replace")
        values = {}
        for line in raw.strip().splitlines():
            if " " in line:
                k, v = line.split(" ", 1)
                values[k] = v
        return values

    def run(self, command, timeout=60):
        """Run one rc line; return (output, status).  Empty status = ok."""
        if self.p is None or self.session is None:
            raise RuntimeError("VtfsTarget is not open")
        st0 = self._status()
        out0 = int(st0.get("out", "0"))
        marker = "__DRAWREC_%d_%d__" % (os.getpid(), time.time_ns() & 0xFFFFFF)
        self.p.writefile("/%s/input" % self.session,
                         (command.rstrip("\n") + "\n").encode())
        self.p.writefile("/%s/input" % self.session,
                         ("echo %s $status\n" % marker).encode())
        deadline = time.monotonic() + timeout
        found = False
        st = st0
        text = ""
        while time.monotonic() < deadline:
            st = self._status()
            out = int(st.get("out", "0"))
            if out > out0:
                start = max(out0, out - 65536)
                data = self.p.read_range("/%s/cons" % self.session,
                                         start, out - start)
                if marker.encode() in data:
                    found = True
                    break
            if st.get("state") == "dead":
                break
            time.sleep(0.05)
        st = self._status()
        out = int(st.get("out", "0"))
        data = self.p.read_range("/%s/cons" % self.session,
                                 out0, max(0, out - out0))
        text = data.decode("utf-8", "replace")
        idx = text.rfind(marker)
        if idx >= 0:
            status = text[idx + len(marker):].split("\n", 1)[0].strip()
            output = text[:idx].rstrip("\n")
            return output, status
        if st.get("state") == "dead":
            return text.rstrip("\n"), "dead"
        return text.rstrip("\n"), ("timeout" if not found else "unknown")

    def close(self):
        """Free only the session we cloned, then close the connection."""
        if self.p is not None and self.session is not None:
            try:
                self.p.writefile("/%s/ctl" % self.session, b"free\n")
            except OSError:
                pass
            self.session = None
        if self.p is not None:
            try:
                self.p.close()
            except OSError:
                pass
            self.p = None

    def __enter__(self):
        return self.open()

    def __exit__(self, *exc):
        self.close()
        return False


# -- local target ------------------------------------------------------

class LocalTarget:
    """Run a local 9P client program against a Server.

    The default program is harness/fakeclient.py, which speaks 9P to the
    server directly (it mounts nothing).  start() waits for the program to
    print a line "ready" on stdout, so tests know its files are open;
    close() terminates and reaps only this child.
    """

    def __init__(self, server, program=None, cwd=None, timeout=10.0):
        self.server = server
        if program is None:
            program = [sys.executable, "-I", FAKECLIENT]
        self.program = list(program) + [server.host, str(server.port)]
        self.cwd = cwd or server.workdir
        self.timeout = timeout
        self.proc = None
        self._lines = []

    def start(self):
        self.proc = subprocess.Popen(self.program, cwd=self.cwd,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, text=True)
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                break
            r, _, _ = select.select([self.proc.stdout], [], [], 0.1)
            if not r:
                continue
            line = self.proc.stdout.readline()
            if not line:
                break
            self._lines.append(line.rstrip("\n"))
            if line.strip() == "ready":
                return self
        raise RuntimeError("local client did not become ready: %s" %
                           " | ".join(self._lines[-5:]))

    def output(self):
        return "\n".join(self._lines)

    def wait(self, timeout=5.0):
        """Wait for the program to exit on its own; True if it did."""
        if self.proc is None:
            return True
        try:
            self.proc.wait(timeout=timeout)
            return True
        except subprocess.TimeoutExpired:
            return False

    def close(self, timeout=5.0):
        if self.proc is None:
            return
        if self.proc.poll() is None:
            self.proc.terminate()
        try:
            out, _ = self.proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            out, _ = self.proc.communicate()
        if out:
            self._lines.extend(out.rstrip("\n").splitlines())
        self.proc = None

    def __enter__(self):
        return self.start()

    def __exit__(self, *exc):
        self.close()
        return False
