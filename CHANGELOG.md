# Changelog

## 1.0.0 - 2026-12-01

First local release.  drawrec records drawterm's `/dev/draw` message stream
and replays it through the same devdraw and libmemdraw code, giving
byte-identical stills and non-flaky headless GUI tests for Plan 9 and 9front
programs.

Built in this release:

- **gui-null.** A headless backend with the screen in memory, an optional
  control FIFO (`mouse`, `key`, `keyname`, `resize`, `shot`, `mark`, `sync`,
  `quit`), and PPM screenshots.  `make CONF=null` is the headless build.
- **Recorder and log format v1.** `DRAWREC=path` records screen setup,
  resizes, console pixels, client open/free, data, ctl and colour-map writes,
  and marks, with monotonic timestamps.  The format is specified in
  `doc/format.md`.
- **Replayer.** `replay/drawreplay` replays a log through the kernel's own
  draw device and writes stills at marks or a time, frames at flushes, and
  frames at a fixed rate over a time range.  `replay/drawrecdump` prints a
  log's header and records.
- **Exactness.** `test/exacttest.sh` records scripted and interactive
  sessions, replays them, and requires every still to be byte-identical.
  The same check covers the `-t` still versus the corresponding `-r` frame.
- **Video.** `replay/mkvideo` turns a log into mp4 (libx264, yuv420p) and gif
  through `ffmpeg`, with a common canvas across resizes.
- **Local draw client.** `test/drawclient` drives the real draw protocol
  through gui-null with no Plan 9 machine: images, fills, lines, ellipses,
  masks, fonts, a public screen, a window, a resize, and an interactive mode
  that draws at the mouse and types keys.
- **Device server.** `devsrv/drawsrv` serves only drawrec's devices over
  9P2000 (`draw`, `winname`, `mouse`, `cursor`, `mousectl`, `cons`,
  `consctl`, `snarf`, `kbd`, `label`) for a 9front target to mount over its
  own `/dev`.  No host directory is exported.
- **GUI harness.** `harness/drawrec.py` starts the server, drives input,
  takes stills, waits for the screen to settle, verifies exact replay,
  compares images and makes video.  `test/liveqemu.py` runs the whole cycle
  against a local QEMU 9front image; `test/live9front.py` does the same
  against a remote target through vtfs.
- **Release tooling.** `make check` runs the format, replay and exactness
  tests on a plain Linux box with no 9front.  `examples/sample.drawrec`
  is a short session from the local client, with replayed stills and a gif.

Known limits: no cursor, input, reads or snarf in the recording; exactness
requires the same drawterm/libmemdraw code and screen channel; logs are
uncompressed; `drawsrv` has no authentication, so run it only for a test and
bind it to the target's address.
