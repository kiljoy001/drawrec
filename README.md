# drawrec

drawrec records the `/dev/draw` protocol stream a Plan 9 or 9front program
sends to drawterm's draw device, and replays those records through the same
devdraw, libmemdraw and font code.  Replay therefore produces the screen the
program actually drew, not a sampled window: stills are byte-identical to the
live screen, timing is exact, and a GUI test can fail for the program's reason
instead of a missed frame.  It runs headless on a Linux host, serves its
devices over 9P to a 9front VM, drives mouse and keyboard input through a
control FIFO, and writes PPM stills, mp4 and gif.

## Try it in ten minutes (plain Linux, no 9front)

You need `make`, a C compiler, Python 3 for the log checker, and, for video,
`ffmpeg`.  The tests need no X11, Wayland, audio, 9front machine or network.

```sh
make CONF=null
make -C replay CONF=null
make -C test CONF=null
make -C devsrv CONF=null
make -C replay drawrecdump
```

This builds a headless drawterm (`CONF=null` selects `Make.null`, the
gui-null backend), the local draw client, the replayer, the 9P device server
and the log dump tool.  The top-level Makefile treats an existing library
archive as current; after changing `kern/` or `gui-null/`, run
`make CONF=null clean` first.

Run the tests:

```sh
make check
```

`make check` builds the headless tools and runs the format test
(`test/rectest.sh`) and the replay/exactness test (`test/exacttest.sh`).  It
needs no 9front and no display.  A real run ends:

```text
check: building headless drawterm and test tools
...
PASS log parses: 518 records, 2914743 bytes, no trailing bytes
PASS header is the scripted size: r=(0, 0, 640, 480) clipr=(0, 0, 640, 480)
PASS first record is S: S
PASS N before first D: N at 2, first D at 3
PASS X at the end: last X at record 516, after it: M
PASS D payloads match sent buffers: 504 D records, 504 sent buffers
PASS P records after the first D (console prints): 6 P records
PASS second S resizes to 800x500: second S r=(0, 0, 800, 500) chan=0x68081828, 2 S records
PASS one M per shot: 4 M records, 4 shots: shots/shot-01.ppm, shots/shot-02.ppm, shots/shot-03.ppm, shots/shot-04.ppm
PASS all
sh test/exacttest.sh
PASS scripted client ran
PASS scripted still count 4
PASS scripted still shot-01.ppm identical
PASS scripted still shot-02.ppm identical
PASS scripted still shot-03.ppm identical
PASS scripted still shot-04.ppm identical
PASS canvas still is 1024 768 (1024 768)
PASS control FIFO appeared
PASS interactive shot 1
PASS interactive shot 2
PASS interactive client exited
PASS interactive shots differ
PASS interactive still int-01.ppm identical
PASS interactive still int-02.ppm identical
PASS t/r agree at 0.1 (frame 2 at 20 fps)
PASS all
check: PASS
```

The repository carries a short recording made with its own local draw client:
`examples/sample.drawrec` (362,719 bytes; no 9front needed).  It was made at
320x240, types `hello drawrec`, clicks three colours and quits.  The mark
stills replay from the log exactly:

![sample still 1](examples/first.png)

![sample still 2](examples/second.png)

![sample animation](examples/sample.gif)

The gif is made by replaying the log through the same devdraw code that made
the live stills.  The commands that produced the committed image are in
[Recording a session](#recording-a-session) and
[Replay and video](#replay-and-video).

## GUI tests on a 9front VM

This is the main use: a 9front VM boots normally, mounts drawrec's devices
over its own `/dev`, and runs the program under test.  The host records the
draw stream, drives input through the FIFO, and compares stills.  The target
does not need a CPU server, an auth server, a listener, or any export of its
file system.

### Requirements

- QEMU (`qemu-system-i386`, or `qemu-system-x86_64` with `--arch amd64`).
- An installed 9front raw disk image that puts its console on COM1 and boots
  to a `term% ` prompt (`console=0 b115200` in `plan9.ini`).  The base
  system's `colors` program is enough for the check.
- Python 3 for `test/liveqemu.py`; `ffmpeg` for the video.
- KVM is used when `/dev/kvm` is readable and writable; it is optional.
- One free port on the host loopback.  drawsrv binds `127.0.0.1:PORT`; QEMU's
  user network forwards the guest's `10.0.2.2:PORT` to it.  Nothing is bound
  to `0.0.0.0`.

There is no login or file transfer in this path: the image is booted with
`snapshot=on`, so QEMU does not modify it, and the test does not copy
anything into it.

### Boot, mount, drive and check

```sh
python3 -I test/liveqemu.py \
    --image /home/scott/Repo/halatha/local/9front-halatha-il-test.img
```

That is the real command used for this release, with the local 9front image.
Substitute any installed 9front image that meets the requirements above.  A
run on this machine printed:

```text
drawsrv on 127.0.0.1:55017
qemu: qemu-system-i386 -enable-kvm -m 1024 -display none -monitor none -serial stdio -no-reboot -netdev user,id=n0 -device ne2k_pci,netdev=n0,mac=52:54:00:44:19:07 -drive file=/home/scott/Repo/halatha/local/9front-halatha-il-test.img,format=raw,if=ide,index=0,snapshot=on
target: term% prompt
target: mounted drawsrv at /tmp/drawrec/mnt
target: started colors
records: N=1 D=7
exact: [('click0.ppm', True), ('click1.ppm', True), ('click2.ppm', True), ('release0.ppm', True), ('release1.ppm', True), ('release2.ppm', True), ('start.ppm', True)]
shots: /home/scott/Repo/drawrec/.scratch/liveqemu/run.3690100/shots
log: /home/scott/Repo/drawrec/.scratch/liveqemu/run.3690100/log
video: /home/scott/Repo/drawrec/.scratch/liveqemu/run.3690100/video.mp4 /home/scott/Repo/drawrec/.scratch/liveqemu/run.3690100/video.gif
```

`N=1 D=7` says the program really opened `/dev/draw` and sent draw data
through the mounted device; seven stills then replayed byte for byte.  The
run directory contains the live stills, the log, the serial console log and
the video.

To see the target-side commands without booting anything:

```sh
python3 -I test/liveqemu.py \
    --image /home/scott/Repo/halatha/local/9front-halatha-il-test.img --dry-run
```

On the target, the important lines are:

```rc
rfork n
mkdir -p /tmp/drawrec/mnt
srv -nqm tcp!10.0.2.2!PORT drawrec.$pid /tmp/drawrec/mnt
rm -f /srv/drawrec.$pid
@{rfork n; bind -b /tmp/drawrec/mnt /dev; font=(); exec colors} &
drawrecpid=$apid
```

`srv -n` says no authentication is required, `-q` suppresses the `/srv`
message, and `-m` mounts the service.  `rfork n` gives the session a private
namespace.  `bind -b` puts the mounted `draw`, `mouse`, `cons` and other
devices at the front of the union `/dev`, so only this program sees them.
`font=()` makes libdraw use its built-in font; a target's own `$font` can
name subfonts that its file system does not have, and libdraw then draws no
text.  Cleanup is:

```rc
echo kill >/proc/$drawrecpid/ctl
unmount /tmp/drawrec/mnt
```

### The harness API

`harness/drawrec.py` is standard-library Python.  `Server` starts drawsrv,
picks a free port, owns the control FIFO and the recording, and offers
`mouse`, `key`, `keyname`, `resize`, `shot`, `mark`, `sync`, `label` and
`quit`.  `wait_for_draw` waits until the screen has settled.  `verify_exact`
replays the log and byte-compares every still.  `compare_ppm` counts
differing pixels and can write a diff image.  `video` makes the mp4 and gif.

A minimal GUI test has this shape (`guest` is a VM console object with
`run(line)`; `test/liveqemu.py` is the complete local QEMU driver):

```python
import sys
sys.path.insert(0, "harness")
import drawrec

MNT = "/tmp/drawrec/mnt"

def test_colors(guest, workdir):
    server = drawrec.Server(workdir, addr="127.0.0.1:0", size="1024x768")
    server.start()
    try:
        for line in drawrec.mount_rc("10.0.2.2", server.port, MNT):
            guest.run(line)
        for line in drawrec.run_rc(MNT, "colors"):
            guest.run(line)

        drawrec.wait_for_draw(server)
        start = server.shot("start")

        server.mouse(160, 150, 1)
        drawrec.wait_for_draw(server, require_change=False)
        clicked = server.shot("clicked")
        server.mouse(160, 150, 0)
        drawrec.wait_for_draw(server, require_change=False)

        assert drawrec.compare_ppm(start, clicked) > 0
    finally:
        for line in drawrec.cleanup_rc(MNT):
            guest.run(line)
        if server.alive():
            server.quit()

    # Every shot has an M record; replay must reproduce each one exactly.
    results = drawrec.verify_exact(server)
    assert results and all(ok for _, ok in results)
```

For golden images, compare a committed reference with the live shot and keep
the diff when it fails:

```python
n = drawrec.compare_ppm("golden/colors-start.ppm", start,
                        tolerance=0, diff_path="artifacts/start.diff.ppm")
if n:
    raise AssertionError("%d pixels differ; see artifacts/start.diff.ppm" % n)
```

On failure, attach the recording and the mp4.  Both come from the server that
was already recording:

```python
server.quit()                  # flush and close the log
log = server.logpath
mp4, gif = drawrec.video(log, "artifacts/fail")
print("recording:", log)
print("video:", mp4)
```

In o9irc's wrapper, `summary = display.stop()` does the same and returns
`summary["log"]` and `summary["video"]` after unmounting and checking the
replay.

`harness/drawrec.py` also has `VtfsTarget`, which runs rc lines on an already
running 9front machine through a vtfs 9P terminal server, and
`test/live9front.py`, the remote-target version of the same capture.  It has
a `--dry-run` that prints the plan and connects to nothing.

The worked example in a real project is o9irc's GUI suite:
`test/drawrec_display.py` wraps this harness in a `Display` object,
`test/test_gui_mock_qemu.py` calls `Display.start()`, `Display.wrap(...)`,
`Display.shot("show")` and `Display.stop()`, and `Display.stop()` returns
`shots`, `log`, `video`, `exact` and `records`.  It also refuses a run that
did not really draw: it requires an `N` record, a `D` record, and stills that
are not all identical.  `test/test_gui_mouse_qemu.py` is the mouse/QEMU test
from the same suite.  Those tests are the model for attaching a recording and
a video to a failing case.

## Recording a session

`DRAWREC=path` turns recording on; an existing file is replaced.  The
recorder appends the screen setup and every resize, console pixels written
outside devdraw, client open and free, every data, ctl and colour-map write,
and marks.  It does not record reads, mouse or keyboard input, the software
cursor, snarf, or backend decorations.  `doc/format.md` is the specification.

### Headless with gui-null

`gui-null` keeps the screen in memory.  The same backend is used by
`drawterm`, `test/drawclient`, `replay/drawreplay` and `devsrv/drawsrv`.

- `DRAWNULL_SIZE=WxH` sets the screen, default `1024x768`.
- `DRAWNULL_CHAN` sets the channel with `strtochan`, for example `x8r8g8b8`
  (default), `r5g6b5` or `m8`.
- `DRAWNULL_CTL=path` creates and serves a control FIFO at `path`.

The FIFO takes one command per line:

| command | effect |
|---|---|
| `mouse X Y BUTTONS` | move or click; buttons are bits 1, 2, 4 |
| `key RUNE` | press and release one UTF-8 character, or `0x41`, `65` |
| `keyname NAME` | press and release a named key |
| `resize W H` | resize the screen |
| `shot PATH` | write the screen as a P6 PPM, atomically via `PATH.tmp` |
| `mark LABEL` | record an `M` mark |
| `sync` | flush the recorder, write `sync FLUSHES BYTES` to `PATH.sync` |
| `quit` | close the recording and exit |

`keyname` names are `enter`, `esc`, `tab`, `backspace`, `del`, `up`, `down`,
`left`, `right`, `home`, `end`, `pgup`, `pgdown`, `ins`, `f1` to `f12`,
`shift`, `ctl`, `alt` and `space`.

The committed sample was recorded this way with the local draw client.  From
the repository root:

```sh
mkdir -p examples/shots
DRAWREC=examples/sample.drawrec DRAWNULL_SIZE=320x240 \
    DRAWNULL_CTL=examples/ctl ./test/drawclient -i -d examples/shots &
pid=$!
while [ ! -p examples/ctl ]; do sleep 0.05; done
send() { printf '%s\n' "$1" > examples/ctl; sleep 0.25; }
sleep 0.4
for i in 1 2 3 4 5 6; do send 'keyname enter'; done
for k in h e l l o; do send "key $k"; done
send 'keyname space'
for k in d r a w r e c; do send "key $k"; done
sleep 0.4
send 'shot examples/shots/first.ppm'
sleep 0.4
send 'mouse 80 180 1'
send 'mouse 160 200 1'
send 'mouse 240 220 4'
send 'mouse 280 200 0'
sleep 0.4
send 'shot examples/shots/second.ppm'
sleep 0.3
send 'quit'
wait $pid
```

The result:

```text
$ ls -l examples/sample.drawrec examples/shots/
-rw-rw-r-- 1 scott scott 362719 Dec  1 00:42 examples/sample.drawrec

examples/shots/:
total 456
-rw-rw-r-- 1 scott scott 230415 Dec  1 00:42 first.ppm
-rw-rw-r-- 1 scott scott 230415 Dec  1 00:42 second.ppm
```

`test/drawclient` without `-i` runs a scripted session (scenes, a moving box,
a window animation, a resize, four shots) and is what `test/rectest.sh` and
`test/exacttest.sh` drive.  `-s MS` sets the delay between steps.  `-d DIR`
is the shot directory.

### Live capture through the device server

`devsrv/drawsrv` is a headless draw terminal on 9P2000.  Build it with
`make -C devsrv CONF=null`.  Flags:

- `-a HOST:PORT` is required (`HOST!PORT` is also accepted).
- `-A` allows a wildcard address; without it `0.0.0.0`, `::` and an empty
  host are refused.
- `-1` serves one connection and exits.
- `-v` logs connections, version, attach and labels.

The served tree is fixed:

| name | source |
|---|---|
| `/` | synthetic directory with exactly the entries below |
| `draw` | `#i/draw`; walks below it pass through to the kernel |
| `winname` | `#i/winname` |
| `mouse` | `#m/mouse` |
| `cursor` | `#m/cursor` |
| `mousectl` | `#m/mousectl` |
| `cons` | `#c/cons` |
| `consctl` | `#c/consctl` |
| `snarf` | `#c/snarf` |
| `kbd` | `#b/kbd` |
| `label` | in-memory window label |

There is no authentication: `Tauth` returns `drawsrv: no authentication
required`, which is why the target uses `srv -n`.  There is no host
directory: a walk cannot leave the table, and `test/srvtest.sh` checks that
walks to `..`, `/`, `env`, `mnt`, `dev` and the other usual paths fail.
`mousectl` and `kbd` are listed when the kernel has those devices; the server
probes them at start-up.

Start it only while a test runs, on the address the target reaches:

```sh
mkdir -p .scratch/srv
DRAWNULL_SIZE=640x480 DRAWNULL_CTL=.scratch/srv/ctl \
    DRAWREC=.scratch/srv/log ./devsrv/drawsrv -a 127.0.0.1:17017 -v &
while [ ! -p .scratch/srv/ctl ]; do sleep 0.1; done
# drive and take shots through .scratch/srv/ctl
printf 'quit\n' > .scratch/srv/ctl
```

On a real 9front target, use the same rc recipe shown in the VM section,
with the host address the target can reach.  `test/live9front.py` does this
through vtfs: it starts drawsrv, mounts it in a fresh target session, runs
`--program` (default `colors`), clicks three cell centres, takes stills,
cleans up the target, checks exactness and makes a video.  `--dry-run`
prints the plan and connects nowhere:

```sh
python3 -I test/live9front.py --dry-run \
    --addr 192.168.1.182:17010 \
    --vtfs 192.168.1.116:15645 \
    --token-file X --vtfs-repo Y
```

## Replay and video

`replay/drawreplay` reads a v1 log and writes PPM frames through the same
devdraw code.  It takes its screen size and channel from the log header, and
it unsets `DRAWREC` and `DRAWNULL_CTL` before booting, so replay does not
record or listen.

| flag | effect |
|---|---|
| `-v` | print each record and a summary to stderr |
| `-c` | put every frame on one canvas: the largest screen in the log, top left, black elsewhere |
| `-m DIR` | write a still at every mark (`LABEL` basename, `.ppm` added) |
| `-f` | select flush frames; this is the default when no `-m`, `-r` or `-t` is given |
| `-r FPS` | write frames at fixed times |
| `-s START`, `-e END` | select a time range in seconds |
| `-t T` | write one still after all records with `t <= T`, then exit |
| `-o OUT` | a `printf` pattern with one `%d`, or `-` for all frames on stdout; with `-t`, the file name |

For the committed sample:

```sh
mkdir -p examples/stills
./replay/drawreplay -m examples/stills examples/sample.drawrec
cmp examples/shots/first.ppm examples/stills/first.ppm
cmp examples/shots/second.ppm examples/stills/second.ppm
```

Both `cmp` calls succeed silently; the live shots and the replayed marks are
byte-identical.

`test/exacttest.sh` also checks the time rule: `-t 0.1` must equal frame 2 of
a 20 fps run.  That is the `PASS t/r agree at 0.1 (frame 2 at 20 fps)` line
in the `make check` output.

`replay/mkvideo` (`mkvideo [-r FPS] [-s START] [-e END] LOG OUTBASE`) pipes
`drawreplay -c -r FPS` into `ffmpeg` and writes `OUTBASE.mp4` (libx264,
yuv420p, even size) and `OUTBASE.gif` (palettegen/paletteuse):

```sh
./replay/mkvideo -r 12 examples/sample.drawrec examples/sample
```

The committed files:

```text
$ ls -l examples/sample.drawrec examples/first.png examples/second.png examples/sample.gif examples/sample.mp4
-rw-rw-r-- 1 scott scott    521 Dec  1 00:42 examples/first.png
-rw-rw-r-- 1 scott scott 362719 Dec  1 00:42 examples/sample.drawrec
-rw-rw-r-- 1 scott scott   7285 Dec  1 00:42 examples/sample.gif
-rw-rw-r-- 1 scott scott  10685 Dec  1 00:42 examples/sample.mp4
-rw-rw-r-- 1 scott scott    639 Dec  1 00:42 examples/second.png
```

`pnmtopng` (netpbm) made the PNGs from the replay marks; ImageMagick's
`convert` works too:

```sh
pnmtopng examples/stills/first.ppm > examples/first.png
pnmtopng examples/stills/second.ppm > examples/second.png
```

`ffmpeg` is required for video; replay itself only needs the drawterm tree.

`replay/drawrecdump` prints a log's header and one line per record:

```sh
./replay/drawrecdump examples/sample.drawrec | sed -n '1,10p'
```

```text
magic DRAWREC
version 1
header-length 44
wall-ns 1796114543989258781
screen 0 0 320 240
clipr 0 0 320 240
chan 0x68081828
0.000001 S 0 36
0.000216 P 0 307216
0.003809 N 1 0
```

## Log format

A log starts with `DRAWREC\n`, a u32 version (1) and a u32 header length,
then a header with the wall-clock start, the screen rectangle, its clip
rectangle and channel.  Each record is a 20-byte header (u32 length, u8
type, 3 pad bytes, u32 client id, u64 monotonic time) and a payload.  Types:

| type | meaning |
|---|---|
| `S` | screen set up or resized |
| `P` | pixels written outside devdraw (the console) |
| `N` | a draw client opened |
| `X` | a client was freed |
| `D` | data write to `/dev/draw/N/data` |
| `C` | ctl write |
| `K` | colour-map write |
| `M` | mark |

All records are written under the draw lock, in the order devdraw applied
them.  The full layout, payloads and ordering rules are in
[`doc/format.md`](doc/format.md).

## Tests

- `make check` — format, replay and exactness on a plain Linux box.
- `sh test/srvtest.sh` — drawsrv on loopback: confinement, walks, stat,
  read-only operations, drawing over 9P, mouse and keyboard input, quit, and
  exact replay of the 9P session.
- `sh test/harnesstest.sh` — the Python harness on loopback: local 9P client,
  mouse, shots, exact replay, video and the rc recipes.
- `python3 -I test/liveqemu.py --image IMAGE` — the real VM capture described
  above.
- `python3 -I test/live9front.py --dry-run ...` — the remote vtfs target plan,
  or a full run with a token file and a reachable target.

All of these passed on this machine for the release, including
`make check` from a clean build, `srvtest`, `harnesstest` and the QEMU run
with seven identical stills.

## Security

drawterm exports the host's files as `/mnt/term` when it runs as a CPU
client.  drawrec does not need that.  `drawsrv` serves only the fixed device
table above, never a host directory, and `test/srvtest.sh` checks that walks
outside it fail.

`drawsrv` has no authentication.  Run it only while a test runs, and bind it
to the address the target reaches.  In the QEMU path it listens on
`127.0.0.1` and QEMU user networking carries the guest to it; on a real LAN
pass the host's LAN address (for example `-a 192.168.1.50:17010`), never
`0.0.0.0` (it refuses wildcard addresses unless `-A`).  Anyone who can reach
it gets a screen, mouse and keyboard, so add dp9ik authentication before ever
leaving it running.

If drawterm itself is started as a client, pass `-r` with a scratch directory,
never `$HOME` or `/`, and never run `listen1 -t exportfs`.  No test in this
repository exports a host directory.

Logs and stills contain everything the program drew, which can include text
typed or shown on screen.  Treat them exactly like screenshots.

## Limits and known issues

- The recording is the `/dev/draw` protocol plus console pixels.  It does not
  contain reads, the software cursor, mouse or keyboard input, snarf, audio,
  window decorations or hardware cursor state.  Stills therefore have no
  cursor; video has no cursor either.
- Exactness depends on running the same devdraw, libmemdraw, libmemlayer and
  libdraw code with the same screen channel.  `doc/format.md` specifies the
  data, but replay is not promised across drawterm versions or build options.
- Logs are uncompressed.  A `P` record for a console update can be a whole
  screen: 640x480 is about 1.2 MB, which is why the committed sample is
  320x240.  Compression is an open question.
- `S` after a resize needs the same screen and channel handling as
  `term.c`; the replayer uses `screensize`, `deletescreenimage` and
  `resetscreenimage`.  A log from a program that resizes in unusual ways is
  still bounded by that path.
- The replayer writes PPM frames.  `mkvideo` needs `/usr/bin/ffmpeg`; there
  is no interactive viewer.
- The QEMU path needs an installed 9front image with a serial console and
  the base `colors` program.  A stock graphical install boots rio, not
  `term%`; set `console=0 b115200` in `plan9.ini` (or use an image that
  already does).
- `drawsrv` is unauthenticated and serves one fixed device table.  Do not
  expose it beyond the test network.
- `$font` on a target can name subfonts the target does not have; libdraw
  then draws no text.  `harness.drawrec.run_rc` clears `$font` for the
  program unless you pass one.

## Upstream

drawterm: `git://git.9front.org/plan9front/drawterm` (fetch only).  drawrec's
changes to upstream files are the recorder hooks in `kern/devdraw.c` and
`kern/term.c`, the `kern/Makefile` entry, `Make.null`, and the new
directories.  libmemdraw and libdraw behaviour is unchanged, which is what
makes exactness work.
