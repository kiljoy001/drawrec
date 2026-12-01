#!/usr/bin/env python3
"""Live capture from a local QEMU 9front target.

usage: test/liveqemu.py --image 9front.img [options]

Boots a disposable QEMU copy of IMAGE with user networking (10.0.2.15,
host 10.0.2.2), waits for the serial console's "term% " prompt, mounts
drawsrv's devices in the target's namespace, runs PROGRAM, drives it through
gui-null's control FIFO, takes stills, and then checks the recording:
every still must replay byte for byte.  It writes the log, stills, an mp4
and a gif under .scratch/liveqemu/run.<pid>/.

The image must be an installed 9front system that boots to a "term% " prompt
on COM1.  The target sees drawsrv on 10.0.2.2 through QEMU's user-mode
network, so drawsrv listens on the host's loopback and nothing is exported
except its device table.

This is the reproducible version of the README's VM walkthrough.  It is not
part of make check: make check needs no VM.
"""

import argparse
import hashlib
import os
import select
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, "harness"))
import drawrec

NIC = {"386": "ne2k_pci", "amd64": "e1000"}
POSITIONS = [(160, 150), (290, 232), (480, 324)]
MNT = "/tmp/drawrec/mnt"
MAC = "52:54:00:44:19:07"


def parse_args():
    ap = argparse.ArgumentParser(description="live drawrec capture from a local QEMU 9front target")
    ap.add_argument("--image", required=True, help="9front disk image that boots to term% on COM1")
    ap.add_argument("--program", default="colors", help="program to run (default colors)")
    ap.add_argument("--size", default="1024x768", help="drawsrv screen size")
    ap.add_argument("--chan", default=None, help="drawsrv screen channel, e.g. m8")
    ap.add_argument("--arch", default="386", choices=sorted(NIC))
    ap.add_argument("--memory", default="1024", help="guest memory in MiB")
    ap.add_argument("--qemu", default=None, help="qemu-system binary (default from --arch)")
    ap.add_argument("--out", default=None, help="output directory (default .scratch/liveqemu/run.<pid>)")
    ap.add_argument("--dry-run", action="store_true", help="print the plan and exit")
    return ap.parse_args()


def qemu_command(args, port=0):
    binary = args.qemu or ("qemu-system-x86_64" if args.arch == "amd64"
                           else "qemu-system-i386")
    cmd = [binary, "-m", str(args.memory), "-display", "none",
           "-monitor", "none", "-serial", "stdio", "-no-reboot",
           "-netdev", "user,id=n0",
           "-device", "%s,netdev=n0,mac=%s" % (NIC[args.arch], MAC),
           "-drive", "file=%s,format=raw,if=ide,index=0,snapshot=on" % args.image]
    if os.access("/dev/kvm", os.R_OK | os.W_OK):
        cmd.insert(1, "-enable-kvm")
    return cmd


class Console:
    """The guest's COM1 on QEMU's stdio, logged as it arrives."""

    def __init__(self, proc, logpath):
        self.proc = proc
        self.logpath = logpath
        self.log = open(logpath, "w", errors="replace")
        self.buffer = ""

    def expect(self, needle, timeout):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            pos = self.buffer.find(needle)
            if pos >= 0:
                end = pos + len(needle)
                self.buffer = self.buffer[end:]
                return True
            if self.proc.poll() is not None:
                return False
            ready, _, _ = select.select([self.proc.stdout], [], [], 0.2)
            if not ready:
                continue
            data = os.read(self.proc.stdout.fileno(), 65536).decode("latin-1")
            self.log.write(data)
            self.log.flush()
            self.buffer += data
        return False

    def send(self, line):
        self.proc.stdin.write((line + "\n").encode())
        self.proc.stdin.flush()

    def run(self, line, timeout=120):
        """Type one rc line and return the output up to the next prompt."""
        self.buffer = ""
        self.send(line)
        if not self.expect("term% ", timeout):
            raise RuntimeError("guest command timed out: %s\n%s" %
                               (line, self.tail()))
        return self.buffer

    def close(self):
        try:
            self.log.close()
        except OSError:
            pass

    def tail(self, n=3000):
        try:
            with open(self.logpath, "r", errors="replace") as f:
                return f.read()[-n:]
        except OSError:
            return ""


def count_records(logpath):
    """Count N and D records without needing the drawrecdump binary."""
    counts = {"N": 0, "D": 0}
    with open(logpath, "rb") as f:
        data = f.read()
    if len(data) < 16 or data[:8] != b"DRAWREC\n":
        raise RuntimeError("%s is not a drawrec log" % logpath)
    version, hlen = struct.unpack_from("<II", data, 8)
    if version != 1:
        raise RuntimeError("%s has version %d" % (logpath, version))
    pos = 16 + hlen
    while pos < len(data):
        length = struct.unpack_from("<I", data, pos)[0]
        kind = chr(data[pos + 4])
        if kind in counts:
            counts[kind] += 1
        pos += 20 + length
    return counts


def all_identical(shots):
    digests = set()
    for path in shots:
        with open(path, "rb") as f:
            digests.add(hashlib.md5(f.read()).hexdigest())
    return len(digests) <= 1


def run(args, workdir):
    os.makedirs(workdir, exist_ok=True)
    os.makedirs(os.path.join(workdir, "shots"), exist_ok=True)
    server = drawrec.Server(workdir, addr="127.0.0.1:0", size=args.size,
                            chan=args.chan)
    proc = None
    console = None
    shots = []
    try:
        server.start()
        print("drawsrv on 127.0.0.1:%d" % server.port, flush=True)
        cmd = qemu_command(args)
        print("qemu: %s" % " ".join(cmd), flush=True)
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        console = Console(proc, os.path.join(workdir, "serial.log"))
        if not console.expect("term% ", 300):
            raise RuntimeError("9front did not reach term%% on COM1\n%s" %
                               console.tail())
        print("target: term% prompt", flush=True)
        console.run("ip/ipconfig ether /net/ether0 10.0.2.15 255.255.255.0 10.0.2.2", 60)
        for line in drawrec.mount_rc("10.0.2.2", server.port, MNT):
            console.run(line, 60)
        print("target: mounted drawsrv at %s" % MNT, flush=True)
        for line in drawrec.run_rc(MNT, args.program):
            console.run(line, 60)
        print("target: started %s" % args.program, flush=True)

        drawrec.wait_for_draw(server, timeout=30)
        shots.append(server.shot("start"))
        for i, (x, y) in enumerate(POSITIONS):
            server.mouse(x, y, 1)
            drawrec.wait_for_draw(server, require_change=False)
            shots.append(server.shot("click%d" % i))
            server.mouse(x, y, 0)
            drawrec.wait_for_draw(server, require_change=False)
            shots.append(server.shot("release%d" % i))
    finally:
        if console is not None:
            for line in drawrec.cleanup_rc(MNT):
                try:
                    console.run(line, 30)
                except Exception:
                    pass
            console.close()
        if proc is not None:
            if proc.poll() is None:
                proc.kill()
            proc.wait()
        if server.alive():
            server.quit()

    problems = []
    counts = None
    try:
        counts = count_records(server.logpath)
        if not counts["N"] or not counts["D"]:
            problems.append("the target did not draw through drawsrv: %r" %
                            (counts,))
    except Exception as e:
        problems.append("record check: %s" % e)
    try:
        if all_identical(shots):
            problems.append("every still is identical; the program drew nothing")
    except Exception as e:
        problems.append("still check: %s" % e)
    if counts is not None:
        print("records: N=%d D=%d" % (counts["N"], counts["D"]))
    try:
        results = drawrec.verify_exact(server)
        print("exact: %s" % results)
    except Exception as e:
        problems.append("exact: %s" % e)
    print("shots: %s" % server.shotsdir)
    print("log: %s" % server.logpath)
    try:
        mp4, gif = drawrec.video(server.logpath,
                                 os.path.join(workdir, "video"))
        print("video: %s %s" % (mp4, gif))
    except Exception as e:
        problems.append("video: %s" % e)
    if problems:
        raise RuntimeError("; ".join(problems) +
                           ("\n" + console.tail() if console else ""))
    return 0


def main():
    args = parse_args()
    if not os.path.isfile(args.image):
        raise SystemExit("image not found: %s" % args.image)
    workdir = args.out or os.path.join(REPO, ".scratch", "liveqemu",
                                       "run.%d" % os.getpid())
    if args.dry_run:
        print("qemu: %s" % " ".join(qemu_command(args)))
        print("target: ip/ipconfig ether /net/ether0 10.0.2.15 255.255.255.0 10.0.2.2")
        for line in drawrec.mount_rc("10.0.2.2", 0, MNT):
            print("target: " + line.replace("!0 ", "!PORT "))
        for line in drawrec.run_rc(MNT, args.program):
            print("target: " + line)
        print("local: mouse and shots through the control FIFO, then replay, check and video")
        print("output: %s" % os.path.abspath(workdir))
        return 0
    return run(args, os.path.abspath(workdir))


if __name__ == "__main__":
    sys.exit(main())
