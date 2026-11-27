#!/usr/bin/env python3
"""Phase 8 live capture: record a program on a real 9front target.

drawsrv runs on this host; the target mounts it with srv(4)/mount and runs
PROGRAM in its own namespace with the drawrec devices at the front of /dev.
The program is driven through the control FIFO, shots are taken, the target
namespace is cleaned up, and the recording is replayed for an exactness
check and a video.

Only --dry-run is meant to be executed from this repository: it prints the
rc lines and local commands without starting the server or connecting to
the target.
"""

import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, "harness"))
import drawrec

ERRFILE = "/tmp/drawrec/prog.err"
# Cell centres of colors on a 1024x768 screen: r=(5,25,1019,763), 16x16 cells
# of 63.4x46.1 pixels, each inset by 1.  (160,150) is in column 2, row 2;
# (290,232) in column 4, row 4; (480,324) in column 7, row 6.  Points on a
# cell boundary such as (320,240) fall on the 2-pixel grid lines.
POSITIONS = [(160, 150), (290, 232), (480, 324)]


def parse_args():
    ap = argparse.ArgumentParser(description="live drawrec capture from a 9front target")
    ap.add_argument("--addr", required=True,
                    help="HOST:PORT drawsrv listens on (the address the target reaches)")
    ap.add_argument("--vtfs", required=True, help="vtfs host:port")
    ap.add_argument("--token-file", required=True, help="vtfs token file")
    ap.add_argument("--vtfs-repo", required=True, help="directory containing p9client.py")
    ap.add_argument("--program", default="colors", help="program to run (default colors)")
    ap.add_argument("--chan", default=None, help="drawsrv screen channel, e.g. m8")
    ap.add_argument("--font", default=None, help="$font for the program on the target")
    ap.add_argument("--mnt", default="/tmp/drawrec/mnt", help="target mount point")
    ap.add_argument("--size", default="1024x768", help="drawsrv screen size")
    ap.add_argument("--out", default=None,
                    help="output directory under .scratch/live (default run.<pid>)")
    ap.add_argument("--dry-run", action="store_true",
                    help="print the plan and exit without connecting anywhere")
    return ap.parse_args()


def workdir_for(out):
    if out is None:
        return os.path.join(REPO, ".scratch", "live", "run.%d" % os.getpid())
    path = os.path.abspath(out)
    if os.path.commonpath([REPO, path]) != REPO:
        raise SystemExit("--out must be inside %s" % REPO)
    return path


def print_plan(args, workdir):
    host, port = drawrec._split_addr(args.addr)
    fd = workdir
    print("drawrec live capture -- dry run (nothing started, nothing connected)")
    print("local: drawsrv")
    extra = " -A" if host in drawrec.WILDCARD else ""
    print("  DRAWNULL_SIZE=%s DRAWNULL_CTL=%s DRAWREC=%s %s%s -v -a %s" %
          (args.size, os.path.join(fd, "ctl"), os.path.join(fd, "log"),
           drawrec.DRAWSRV, extra, drawrec._fmt_addr(host, port)))
    if port == 0:
        print("  note: port 0 means drawsrv picks a free port at start;")
        print("        mount_rc below would use the chosen port")
    print("target: mount rc")
    for line in drawrec.mount_rc(host, port, args.mnt):
        print("  " + line)
    print("target: run rc")
    for line in drawrec.run_rc(args.mnt, args.program, args.font, ERRFILE):
        print("  " + line)
    print("local: wait_for_draw; shot %s" % os.path.join(fd, "shots", "start.ppm"))
    for i, (x, y) in enumerate(POSITIONS):
        print("local: mouse %d %d 1; wait_for_draw; shot %s" %
              (x, y, os.path.join(fd, "shots", "click%d.ppm" % i)))
        print("local: mouse %d %d 0; wait_for_draw; shot %s" %
              (x, y, os.path.join(fd, "shots", "release%d.ppm" % i)))
    print("target: cleanup rc")
    for line in drawrec.cleanup_rc(args.mnt):
        print("  " + line)
    parent = os.path.dirname(args.mnt.rstrip("/"))
    if parent == "/tmp/drawrec" or parent.startswith("/tmp/drawrec/"):
        print("  rm -rf %s" % parent)
    print("local: server quit; %s -m %s %s" %
          (drawrec.DRAWREPLAY, os.path.join(fd, "exact"), os.path.join(fd, "log")))
    print("local: %s -r 30 %s %s" %
          (drawrec.MKVIDEO, os.path.join(fd, "log"), os.path.join(fd, "video")))


def run(args, workdir):
    os.makedirs(workdir, exist_ok=True)
    os.makedirs(os.path.join(workdir, "shots"), exist_ok=True)
    server = drawrec.Server(workdir, addr=args.addr, size=args.size, chan=args.chan)
    target = None
    try:
        server.start()
        print("drawsrv on %s:%d" % (server.host, server.port), flush=True)
        target = drawrec.VtfsTarget(args.vtfs, args.token_file, args.vtfs_repo)
        target.open()

        def rc(line, strict=True):
            out, status = target.run(line)
            if out:
                print(out)
            if strict and status:
                raise RuntimeError("rc failed (%s): %s" % (status, line))

        for line in drawrec.mount_rc(server.host, server.port, args.mnt):
            rc(line)
        print("mounted on %s" % args.mnt, flush=True)
        for line in drawrec.run_rc(args.mnt, args.program, args.font, ERRFILE):
            rc(line)
        print("started %s" % args.program, flush=True)

        paths = []
        drawrec.wait_for_draw(server)
        paths.append(server.shot("start"))
        for i, (x, y) in enumerate(POSITIONS):
            server.mouse(x, y, 1)
            drawrec.wait_for_draw(server, require_change=False)
            paths.append(server.shot("click%d" % i))
            server.mouse(x, y, 0)
            drawrec.wait_for_draw(server, require_change=False)
            paths.append(server.shot("release%d" % i))

    finally:
        # clean up on the target even when a step above failed
        if target is not None and target.session is not None:
            try:
                out, _ = target.run("cat %s" % ERRFILE)
                if out:
                    print("program stderr:\n" + out)
                for line in drawrec.cleanup_rc(args.mnt):
                    target.run(line)
                parent = os.path.dirname(args.mnt.rstrip("/"))
                if parent == "/tmp/drawrec" or parent.startswith("/tmp/drawrec/"):
                    target.run("rm -rf %s" % parent)
            except Exception as e:
                print("cleanup on target failed: %s" % e, file=sys.stderr)
        if target is not None:
            target.close()
        if server.alive():
            server.quit()

    results = drawrec.verify_exact(server)
    bad = [name for name, ok in results if not ok]
    if bad:
        raise RuntimeError("replay differs: %s" % ", ".join(bad))
    mp4, gif = drawrec.video(server.logpath, os.path.join(workdir, "video"))
    print("shots: %s" % os.path.join(workdir, "shots"))
    print("log: %s" % server.logpath)
    print("video: %s %s" % (mp4, gif))
    print("exact: %d stills identical" % len(results))


def main():
    args = parse_args()
    workdir = workdir_for(args.out)
    if args.dry_run:
        print_plan(args, workdir)
        return 0
    if not os.path.exists(args.token_file):
        raise SystemExit("token file not found: %s" % args.token_file)
    run(args, workdir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
