# drawrec

drawrec records the `/dev/draw` message stream that reaches drawterm's
devdraw (`kern/devdraw.c`), runs drawterm headless with an in-memory screen,
and replays the stream through the same devdraw/libmemdraw code. Replay
gives byte-exact stills and video without sampling a window. It is built
from drawterm with new files plus one-line hooks in `kern/devdraw.c`
(client open/free and data/ctl/colormap writes), `kern/term.c` (screen
setup and console pixels), and `kern/Makefile` (`drawrec.$O`).

## Build

```sh
make CONF=null clean
make CONF=null
make -C replay CONF=null
make -C devsrv CONF=null
make -C test CONF=null
make -C replay drawrecdump
```

These commands build `./drawterm`, `test/drawclient`, `replay/drawreplay`,
`devsrv/drawsrv` and the dump tool. `CONF=null` selects `Make.null`:
headless, with no X11, Wayland or audio libraries.

The top-level Makefile treats an existing sub-library archive as up to date.
After changing `kern/`, `gui-null/` or another library source, run
`make CONF=null clean` and build again. Programs in `replay/` and `devsrv/`
link the already-built libraries.

## Headless screen: gui-null

`gui-null` keeps the screen in memory. `drawterm`, `test/drawclient`,
`replay/drawreplay` and `devsrv/drawsrv` all use it in this tree.

Environment:

- `DRAWNULL_SIZE=WxH` sets the screen size, default `1024x768`.
- `DRAWNULL_CHAN` sets the channel with `strtochan`, for example
  `x8r8g8b8` (the default), `r5g6b5` or `m8`.
- `-g WxH` sets the size when drawterm parses the option. A leading `=` and
  trailing offsets are ignored.
- `DRAWNULL_CTL=path` creates a control FIFO at `path` and serves it.

The FIFO takes one command per line:

| command | effect |
|---|---|
| `mouse X Y BUTTONS` | move or click; buttons are bits 1, 2, 4 |
| `key RUNE` | press and release one UTF-8 character, or a number such as `0x41` or `65` |
| `keyname NAME` | press and release a named key |
| `resize W H` | resize the screen |
| `shot PATH` | write the screen as a P6 PPM to `PATH` (via `PATH.tmp`) |
| `mark LABEL` | record a mark with this label |
| `sync` | flush the recorder and write `sync FLUSHES BYTES` to `PATH.sync` |
| `quit` | close the recording and exit |

`keyname` names: `enter`, `esc`, `tab`, `backspace`, `del`, `up`, `down`,
`left`, `right`, `home`, `end`, `pgup`, `pgdown`, `ins`, `f1` to `f12`,
`shift`, `ctl`, `alt`, `space`.

Example with the local test client (interactive mode):

```sh
mkdir -p .scratch/readme/shots
DRAWNULL_SIZE=640x480 DRAWNULL_CTL=.scratch/readme/ctl \
    ./test/drawclient -i -d .scratch/readme/shots &
while [ ! -p .scratch/readme/ctl ]; do sleep 0.1; done
echo 'mouse 100 100 1' > .scratch/readme/ctl
echo 'shot .scratch/readme/shots/fifo.ppm' > .scratch/readme/ctl
echo 'quit' > .scratch/readme/ctl
wait
```

## Recording

`DRAWREC=path` writes a version 1 log at `path`; an existing file is
replaced. The recorder writes the screen setup and every resize, console
pixels from `kern/term.c`, draw client open/free, data, ctl and colormap
writes, and marks. It does not write reads, the software cursor, mouse or
keyboard input, or anything the backend draws outside the screen image. See
`doc/format.md`.

```sh
mkdir -p .scratch/readme/shots-rec
DRAWREC=.scratch/readme/log DRAWNULL_SIZE=640x480 \
    ./test/drawclient -d .scratch/readme/shots-rec -s 5
```

`test/drawclient -s MS` pauses `MS` milliseconds between drawing steps. The
recording above includes the moving box and window animation, so it is also
usable for video.

## Device server: devsrv/drawsrv

`drawsrv` serves a draw terminal over 9P2000 for a 9front machine.

Flags:

- `-a HOST:PORT` (required) is the listen address; `HOST!PORT` is accepted.
- `-A` allows a wildcard address. Without it, an empty host, `0.0.0.0` or
  `::` is refused.
- `-1` serves one connection and exits.
- `-v` logs connections, version, attaches and labels.

The tree is fixed:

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

There is no authentication. `Tauth` returns
`drawsrv: no authentication required`, so a target needs no credentials;
the recipe below uses `srv -n`. `drawsrv` has no other files: a walk cannot
leave the table. `mousectl` and `kbd` are listed when the kernel has those
devices; the server probes them at start-up.

Local start and quit:

```sh
mkdir -p .scratch/readme/srv
DRAWNULL_SIZE=640x480 DRAWNULL_CTL=.scratch/readme/srv/ctl \
    DRAWREC=.scratch/readme/srv/log ./devsrv/drawsrv -a 127.0.0.1:17017 -v &
while [ ! -p .scratch/readme/srv/ctl ]; do sleep 0.1; done
echo 'quit' > .scratch/readme/srv/ctl
wait
```

On the 9front target (rc, not run from this repository). `srv -n` disables
authentication, `-q` quiets the `/srv` message, and `-m` mounts the service;
without `-m`, `srv` only posts the file. `rfork n` makes the namespace
private to this session. `drawrecpid` holds the program's process id;
`$pid` is rc's own pid and must not be assigned.

```rc
rfork n
mkdir -p /tmp/drawrec/mnt
srv -nqm tcp!HOST!PORT drawrec.$pid /tmp/drawrec/mnt
rm -f /srv/drawrec.$pid
@{rfork n; bind -b /tmp/drawrec/mnt /dev; exec colors} &
drawrecpid=$apid
```

Cleanup on the target:

```rc
echo kill >/proc/$drawrecpid/ctl
unmount /tmp/drawrec/mnt
```

Run a server only while a test runs. Bind it to the address the target
reaches, never a wildcard address.

## Replay

`replay/drawreplay` reads a log and writes PPM frames.

- `-v` prints each record and a summary to stderr.
- `-c` puts every frame on one canvas: the largest screen seen in the
  log's `S` records, with the screen at the top left and the rest black.
- `-m DIR` writes a still at each mark. The name is the mark label's
  basename, with `.ppm` added if needed.
- `-f` writes a frame after each flush. This is the default when no
  `-m`, `-r` or `-t` is given.
- `-r FPS` writes frames at fixed times.
- `-s START` and `-e END` select the time range in seconds.
- `-t T` writes one still after all records with `t <= T` and exits.
- `-o OUT` is a `printf` pattern with one `%d` (frame number from 0), or
  `-` for all frames concatenated on stdout. With `-t`, `OUT` is the file
  name.

```sh
mkdir -p .scratch/readme/marks
./replay/drawreplay -m .scratch/readme/marks .scratch/readme/log
./replay/drawreplay -t 0.1 -o .scratch/readme/still.ppm .scratch/readme/log
mkdir -p .scratch/readme/frames
./replay/drawreplay -c -r 30 -s 0 -e 0.2 \
    -o .scratch/readme/frames/f%04d.ppm .scratch/readme/log
./replay/drawreplay -c -r 30 -o - .scratch/readme/log \
    > .scratch/readme/frames.ppm
./replay/drawreplay -f -o .scratch/readme/flush%02d.ppm .scratch/readme/log
./replay/drawreplay -v -t 0.05 -o .scratch/readme/verbose.ppm \
    .scratch/readme/log
```

`replay/mkvideo` (`mkvideo [-r FPS] [-s START] [-e END] LOG OUTBASE`)
pipes `drawreplay -c -r FPS -o -` into ffmpeg and writes `OUTBASE.mp4`
(libx264, yuv420p, even size) and `OUTBASE.gif`
(palettegen/paletteuse).

```sh
./replay/mkvideo -r 30 .scratch/readme/log .scratch/readme/demo
ls -l .scratch/readme/demo.mp4 .scratch/readme/demo.gif
```

`replay/drawrecdump` prints a log's header and one line per record.

```sh
./replay/drawrecdump .scratch/readme/log | sed -n '1,5p'
```

## Tests

- `sh test/rectest.sh` records a scripted client, then checks the log:
  header, first `S`, `N` before the first `D`, `X` at the end, `D`
  payloads equal to what the client wrote, console `P` records, a second
  `S` after the resize, and one `M` per shot.
- `sh test/exacttest.sh` records scripted and interactive sessions, replays
  them, and requires every still to be byte-identical. It also checks
  `-t T` against the `-r` frame at the same time.
- `sh test/srvtest.sh` starts `drawsrv` on 127.0.0.1 and exercises the 9P
  tree: confinement, walks, stat, read-only operations, drawing over 9P,
  mouse and keyboard input, quit, and exact replay of the 9P session.
- `sh test/harnesstest.sh` tests the Python harness on 127.0.0.1: a local
  9P client, mouse input, shots, exact replay, a video, and the rc
  recipes.

```sh
sh test/rectest.sh
sh test/exacttest.sh
sh test/srvtest.sh
sh test/harnesstest.sh
```

`test/live9front.py` is the live capture against a real 9front target. It
starts `drawsrv` on `--addr`, mounts it through a vtfs session, runs
`--program` (default `colors`), drives mouse clicks, takes shots, cleans
up, checks exactness and makes a video. `--dry-run` prints the plan and
connects to nothing. The token file and vtfs repository are not read in a
dry run.

```sh
python3 -I test/live9front.py --dry-run \
    --addr 192.168.1.182:17010 \
    --vtfs 192.168.1.116:15645 \
    --token-file X --vtfs-repo Y
```

## Harness

`harness/drawrec.py` is a small Python API for tests:

- `Server(workdir, addr="127.0.0.1:0", size="1024x768", record=True)`
  starts `drawsrv`, picks a free port for port 0, and provides
  `mouse`, `key`, `keyname`, `resize`, `mark`, `shot`, `sync`, `label`
  and `quit`.
- `wait_for_draw(server, timeout=10, quiet=0.5)` polls `sync` and returns
  when the flush count has changed and then stayed unchanged for `quiet`
  seconds. It raises on timeout.
- `verify_exact(server)` replays the log after the server has quit and
  byte-compares every shot with its mark still. It returns
  `(name, identical)` pairs and raises on a mismatch by default.
- `compare_ppm(a, b, tolerance=0, diff_path=None)` counts differing pixels
  and can write a diff PPM with differing pixels red.
- `video(logpath, outbase, fps=30)` runs `mkvideo`.
- `VtfsTarget(conn, token_file, vtfs_repo)` runs rc lines on a 9front
  target through a vtfs 9P terminal server. It clones its own session and
  frees only that session.

`harness/fakeclient.py` is a local 9P client used by the self-test. It
draws a rectangle at each mouse event and exits on `q` from the console.

## Log format

The file starts with:

| size | field |
|---|---|
| 8 | magic `DRAWREC\n` |
| 4 | u32 version, 1 |
| 4 | u32 header length H |
| 8 | u64 wall-clock start, ns since the Unix epoch |
| 16 | i32 screen `r`: min.x, min.y, max.x, max.y |
| 16 | i32 `clipr`: min.x, min.y, max.x, max.y |
| 4 | u32 `chan` of the screen at the start |

H is 44 in version 1. Readers skip unknown bytes using H.

Each record is a 20-byte header plus L payload bytes:

| size | field |
|---|---|
| 4 | u32 payload length L |
| 1 | u8 type |
| 3 | pad, zero |
| 4 | u32 client id, 0 if not a client event |
| 8 | u64 t, ns from the start of recording |
| L | payload |

Types: `S` screen set up or resized, `P` pixels written outside devdraw,
`N` draw client opened, `X` client freed, `D` data write, `C` ctl write,
`K` colour map write, `M` mark. `doc/format.md` gives each payload and the
ordering rules.

## Security

drawterm exports the host's files as `/mnt/term` when it runs as a CPU
client. drawrec does not need that: `drawsrv` serves only its device table,
never a host directory, and `srvtest` checks that walks elsewhere fail.

If drawterm is ever started as a client, always pass `-r` with a scratch
directory, never `$HOME` or `/`, and never run `listen1 -t exportfs`.

`drawsrv` has no authentication. Run it only while a test runs, and bind it
to the address the target reaches, never `0.0.0.0` (it refuses unless
`-A`). Anyone who can reach it gets a screen, mouse and keyboard.

Logs and stills contain everything that was drawn, including typed text.
Treat them like screenshots.

## Upstream

drawterm: `git://git.9front.org/plan9front/drawterm`. drawrec keeps the
changes to upstream files to the hooks listed at the top, so rebasing onto
upstream stays small.
