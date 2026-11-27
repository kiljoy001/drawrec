#!/usr/bin/env python3
"""Harness self-test on 127.0.0.1: Server + fakeclient + exact replay."""

import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, "harness"))
import drawrec

failures = 0


def check(ok, name, detail=""):
    global failures
    print(("PASS " if ok else "FAIL ") + name + (": " + detail if detail else ""))
    if not ok:
        failures += 1


def main():
    workdir = os.path.join(REPO, ".scratch", "harnesstest", "run.%d" % os.getpid())
    os.makedirs(workdir, exist_ok=True)
    server = drawrec.Server(workdir, addr="127.0.0.1:0", size="640x480")
    target = None
    try:
        server.start()
        check(True, "server started", "%s:%d" % (server.host, server.port))
        check(server.host == "127.0.0.1", "server on loopback")

        target = drawrec.LocalTarget(server)
        target.start()
        check(True, "fakeclient ready")

        shots = []
        p0 = server.shot("start")
        shots.append(p0)
        check(os.path.exists(p0), "start shot", p0)

        server.mouse(120, 120, 1)
        drawrec.wait_for_draw(server)
        p1 = server.shot("click1")
        shots.append(p1)
        check(os.path.exists(p1), "click1 shot")

        server.mouse(340, 260, 1)
        drawrec.wait_for_draw(server)
        p2 = server.shot("click2")
        shots.append(p2)
        check(os.path.exists(p2), "click2 shot")

        server.mouse(340, 260, 0)
        drawrec.wait_for_draw(server)
        p3 = server.shot("click3")
        shots.append(p3)
        check(os.path.exists(p3), "click3 shot")

        n = drawrec.compare_ppm(p1, p2)
        check(n > 0, "two clicks differ", "%d pixels" % n)
        if n == 0:
            drawrec.compare_ppm(p1, p2,
                                diff_path=os.path.join(workdir, "click.diff.ppm"))
        n2 = drawrec.compare_ppm(p2, p3)
        check(n2 > 0, "button up differs", "%d pixels" % n2)

        server.key("q")
        exited = target.wait(5)
        target.close()
        out = target.output()
        target = None
        check(exited and "quit" in out, "fakeclient quit on q",
              out.strip().splitlines()[-1] if out.strip() else "")
    except Exception as e:
        check(False, "harness setup", str(e))
    finally:
        if target is not None:
            target.close()
        if server.alive():
            server.quit()

    try:
        server.quit()
        results = drawrec.verify_exact(server)
        check(bool(results) and all(ok for _, ok in results),
              "replay exact", str(results))
        mp4, gif = drawrec.video(server.logpath,
                                 os.path.join(workdir, "video"))
        check(os.path.getsize(mp4) > 0 and os.path.getsize(gif) > 0,
              "video made", "%s %s" % (mp4, gif))
    except Exception as e:
        check(False, "replay/video", str(e))

    # -- rc recipes ----------------------------------------------------
    mnt = "/tmp/drawrec/mnt"
    mount = drawrec.mount_rc("192.168.1.50", 17010, mnt)
    want_mount = [
        "rfork n",
        "mkdir -p /tmp/drawrec/mnt",
        "srv -nqm tcp!192.168.1.50!17010 drawrec.$pid /tmp/drawrec/mnt",
        "rm -f /srv/drawrec.$pid",
    ]
    check(mount == want_mount, "mount_rc", str(mount))

    run = drawrec.run_rc(mnt, "colors")
    want_run = [
        "@{rfork n; bind -b /tmp/drawrec/mnt /dev; font=(); exec colors} &",
        "drawrecpid=$apid",
    ]
    check(run == want_run, "run_rc", str(run))

    clean = drawrec.cleanup_rc(mnt)
    want_clean = [
        "echo kill >/proc/$drawrecpid/ctl",
        "unmount /tmp/drawrec/mnt",
    ]
    check(clean == want_clean, "cleanup_rc", str(clean))

    if failures:
        print("FAIL all")
        return 1
    print("PASS all")
    return 0


if __name__ == "__main__":
    sys.exit(main())
