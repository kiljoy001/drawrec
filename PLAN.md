# drawrec plan

drawrec records the /dev/draw message stream a Plan 9 program sends to
drawterm's draw device, and replays it through the same code to get exact
screenshots, smooth video, and pixel-exact GUI regression tests. It is built
from drawterm, reusing drawterm's draw device and graphics libraries
unchanged, so a replay renders exactly what drawterm rendered live.

## Why record draw messages

A screen recorder (VNC, /dev/screen polling) samples pixels: it drops frames
and is only as smooth as its sampling rate. drawrec records the drawing
commands themselves (allocate, draw, string, load, flush) with timestamps.
Replaying them through the same devdraw and libmemdraw gives every frame the
program drew, at any frame rate, byte for byte.

## What drawterm already provides

| drawterm part | role in drawrec | change |
|---|---|---|
| `kern/devdraw.c` | the draw device: parses and applies every message | one hook per event (record) |
| `libmemdraw`, `libmemlayer` | rendering into memory images | none |
| `libdraw` (fonts, subfonts, image formats) | used by devdraw and the replayer | none |
| `kern/` (chan, dev, devmouse, devkbd, devcons, ...) | the small kernel devdraw runs in | none |
| `kern/term.c` | drawterm's own console drawn on the screen | one hook (record console pixels) |
| `cpu.c`, `libauth*`, `libsec` | rcpu connection and auth to a CPU server | none |
| `gui-*` backends (`screeninit`, `flushmemscreen`, `setcursor`, ...) | the screen | new backend `gui-null` |
| `Make.*` / `CONF=` | per-platform builds | new `Make.null` |

The backend interface in `kern/screen.h` is small, which is what makes a
headless backend and a replay viewer cheap: a backend provides the screen
image, flushes, cursor and colour map, and feeds mouse and keyboard events in
through `mousetrack`/`absmousetrack` and the keyboard queue.

## New pieces

1. **gui-null** (`gui-null/`, `Make.null`): a backend with the screen in
   memory and no window. A control FIFO (`DRAWNULL_CTL=path`) takes
   `mouse X Y BUTTONS`, `key RUNE`, `keyname NAME`, `resize W H`,
   `shot PATH` and `quit`. Input goes through drawterm's normal input path.
2. **Recorder** (`kern/drawrec.c`, on when `DRAWREC=path` is set): appends
   every event to a log, with CLOCK_MONOTONIC nanoseconds and the client id.
3. **Log format v1** (`doc/format.md`): magic `DRAWREC\n`, u32 version,
   header with its length; records are `u32 len, u8 type, pad[3], u32 client,
   u64 ns, payload`. Types: `S` screen geometry and channel, `N`/`X` client
   opened/freed, `D` data write, `C` ctl write, `K` colour map, `P` console
   pixels drawn by term.c (so exactness holds when drawterm prints on the
   screen), `M` mark (a `shot`, or a mark from the control FIFO).
4. **Replayer** (`replay/`): links libkern, libmemdraw, libmemlayer, libdraw
   and gui-null, and feeds the log back into the kernel's own /dev/draw in
   order. Emits PPM frames at every mark, every flush, or a fixed fps from the
   timestamps; a still at time T; a time range.
5. **Video** (`replay/mkvideo`): log to mp4 and gif through
   `ffmpeg -f image2pipe`.
6. **Viewer** (later): the replayer on a real backend (gui-x11 or gui-wl), so
   a recording plays back in a drawterm window at real speed, with pause,
   step and seek. This is "replaying the stream through drawterm" for a
   person rather than a test.

## Hooks into drawterm

Kept to one call per event so drawrec rebases onto upstream drawterm easily:

- `devdraw.c`: client open (`N`), client free (`X`), each data write before
  `drawmesg` (`D`), ctl writes (`C`), colour map writes (`K`).
- `term.c`: `screenwin` and `screenflush` record the console's pixels (`P`).
- `main.c` / backend start: the screen's size and channel (`S`).

Everything else lives in new files. No change to libmemdraw or libdraw.

## Phases

Each phase ends with its tests passing on pop-os, committed on branch
`drawrec`. Nothing is pushed.

1. **gui-null.** `make CONF=null` builds a headless drawterm. Test: start it
   with a control FIFO, take a `shot`, quit; the PPM has the configured size.
2. **Recorder and format.** `DRAWREC=log` writes v1 logs; `doc/format.md`.
   Test: a draw client (below) produces a log whose records decode and match
   what it sent.
3. **Replayer.** Frames at marks, flushes and fixed fps; still at T.
4. **Exactness test.** Record a session with `shot`s taken from the live
   headless screen, replay, render the marks, compare with `cmp`. Must be
   identical. This is the core claim of the project.
5. **Video.** `mkvideo` makes mp4 and gif; a sample in `.scratch/`.
6. **Local draw client for tests.** A small program built from the drawterm
   tree that drives devdraw with real draw protocol (allocate images, fill,
   draw, load a subfont and draw a string, flush, resize), so phases 1 to 5
   are tested with no Plan 9 machine.
7. **README** with record, headless, replay, video, format and security.
8. **Live capture** (needs Scott's go-ahead and a target): connect the
   headless drawterm to a CPU server with rcpu and auth (vm5's live CD or
   dev9p), run a real program (an o9irc GUI test, rio), record, replay,
   check exactness against live shots.
9. **GUI test harness**: a library the o9irc tests (`test_gui_mouse_qemu.py`,
   `test_gui_mock_qemu.py`) use: start the program under headless drawterm,
   drive mouse and keys through the FIFO, take stills, compare against
   reference images, attach a video to a failing test.
10. **Viewer** on gui-x11/gui-wl.

## Tests

- Unit: log encode/decode; FIFO command parsing.
- Integration on pop-os: the local draw client through gui-null; record,
  replay, and the byte-exact comparison; video build.
- Live (phase 8 on): the same exactness check with a real 9front program.

## Security

drawterm shares the host's files with the remote side as /mnt/term. Every
way drawrec starts drawterm (scripts, tests, docs) passes `-r` with a scratch
directory, never `$HOME` or `/`, and nothing exports the host file system
(no `listen1 -t exportfs`). Logs contain everything the program drew, which
can include text typed or shown on screen; treat them like screenshots.

## Keeping up with drawterm

`upstream` is git://git.9front.org/plan9front/drawterm (fetch only; push is
disabled). drawrec's changes are new files plus the hooks listed above, so
`git rebase upstream/front` stays small. Any change to libmemdraw or devdraw
behaviour itself is out of bounds: exactness depends on running the same
code.

## Related work

Searched November 2026: no record or replay tool for the Plan 9 draw
protocol turned up. 9front captures stills per window (rio's /dev/wsys,
topng). Apache Guacamole records its display protocol with timing and turns
it into video (guacenc), the closest analogue, but it re-renders with its own
encoder. VNC recorders replay pixels. X11's RECORD extension and Xnee record
protocol traffic but replay input, not rendering. Not yet checked: the full
9fans archive, the 9front mailing list, IWP9 proceedings.

## Open questions

- Live target for phase 8: vm5 (live CD, cpu listener and auth to set up in
  /tmp) or dev9p.
- Should logs be compressed (most of a log is repeated draw ops)?
- Cursor: record cursor changes and draw the cursor into frames, or leave it
  out of stills (better for exact comparisons) and only add it to video?
