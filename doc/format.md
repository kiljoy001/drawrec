# drawrec log format, version 1

A drawrec log records every change to the screen's memory, in the order it
happened, so a replayer running the same devdraw/libmemdraw code rebuilds the
screen exactly. All integers are little-endian. Files are written by
`kern/drawrec.c`.

## File header

| offset | size | field |
|---|---|---|
| 0 | 8 | magic, the bytes `DRAWREC\n` |
| 8 | 4 | u32 version = 1 |
| 12 | 4 | u32 header length H (bytes that follow) |

The header body is H bytes. Version 1 defines the first 44:

| offset | size | field |
|---|---|---|
| 0 | 8 | u64 wall-clock start, ns since the Unix epoch |
| 8 | 16 | i32 screen `r`: min.x, min.y, max.x, max.y |
| 24 | 16 | i32 screen `clipr`: min.x, min.y, max.x, max.y |
| 40 | 4 | u32 `chan` of the screen at the start |

Readers must skip any bytes past the fields they know, and must use H to
find the first record.

## Records

Each record is a 20-byte header followed by L payload bytes:

| offset | size | field |
|---|---|---|
| 0 | 4 | u32 payload length L |
| 4 | 1 | u8 type (ASCII, see below) |
| 5 | 3 | pad, zero |
| 8 | 4 | u32 client id, 0 when not a client event |
| 12 | 8 | u64 t, ns since the start of recording (CLOCK_MONOTONIC) |
| 20 | L | payload |

The record types are:

### `S` - screen set up or resized

Payload, 36 bytes:

| size | field |
|---|---|
| 16 | i32 `r` |
| 16 | i32 `clipr` |
| 4 | u32 `chan` |

Emitted at the top of `screenwin()` in `kern/term.c`, which runs at start-up
and after every resize, once the backend has set the screen up. The first `S`
comes right after the file header. On a later `S` (a resize) the replayer must
allocate a new screen of this size and channel, set its `clipr`, and then do
what `term.c`'s resize does after redrawing the console: drop devdraw's
screen image and make a new one (`deletescreenimage`, `resetscreenimage`),
which publishes the next `noborder.screen.N` name.

### `P` - pixels written outside devdraw

Payload: 16 bytes of i32 `rect`, then the raw bytes of the screen image for
that rectangle, exactly as `unloadmemimage()` returns them, with no row
padding beyond the image's own line width.

Emitted from `kern/term.c` at the end of `screenwin()` (the whole screen,
just before its flush) and in `screenflush()` for the console's dirty
rectangle. The rectangle is clipped to the screen's `r`; empty rectangles are
not recorded. `P` describes pixels that devdraw did not draw, so a replayer
applies these bytes directly to the screen image after replaying the
preceding records.

### `N` - draw client opened

Client id = slot+1, the N in `/dev/draw/N`. No payload. Recorded in
`drawopen()` when a `Qnew` open creates a client.

### `X` - draw client freed

Client id = slot+1. No payload. Recorded in `drawclose()` when the reference
count drops to zero, before the client's images are freed.

### `D` - data write to `/dev/draw/N/data`

Payload: the bytes exactly as written, a sequence of draw protocol messages.
Recorded in `drawwrite()` for `Qdata`, inside the draw lock and before
`drawmesg()`, so replaying the same bytes through `drawmesg()` gives the same
result, including any error.

### `C` - control write to `/dev/draw/N/ctl`

Payload: the 4 bytes written. Recorded before the value is decoded.

### `K` - colour map write to `/dev/draw/N/colormap`

Payload: the text exactly as written. Recorded before parsing; an invalid
colormap write is recorded too and fails the same way on replay.

### `M` - mark

Payload: a label, no terminating NUL. Marks are points a replayer or a test
should stop at, for example the path of a screenshot. The writer flushes the
log after every `M`, so a harness that waits for the screenshot file also
sees the log up to that point.

## Ordering guarantees

All records are written while the draw lock (`drawlock`) is held: devdraw's
`dlock()` is `qlock(&drawlock)` and `term.c` holds it as well. Thus the order
in the file is the order in which the draw term applied the changes. In
particular a `D` record is written before its messages are executed, `C` and
`K` before they are parsed, `X` before the client's images are freed, and the
`S` and `P` records for the console are written before the corresponding
flush.

Time `t` comes from CLOCK_MONOTONIC; it is relative to the start of
recording, not to the wall-clock field of the header. Wall-clock start and
`t` can be combined to get wall-clock times of frames.

## What is captured, and what is not

Captured: screen creation/resize, every draw data write, ctl and colour map
writes, client creation and destruction, console pixel changes, and marks.

Not captured:

- Reads (from `/dev/draw`, `/dev/draw/N/ctl`, `/dev/draw/N/colormap`,
  `/dev/draw/N/refresh`) because they do not change any image.
- The software mouse cursor: it is drawn by a GUI backend at flush time and
  is not part of the screen image in this backend. Stills and frames contain
  no cursor.
- Mouse and keyboard input events. A replay does not need them: whatever
  the program drew in response to input is in its `D` records.
- Clipboard/snarf contents.
- Anything drawn only by the backend itself (window decorations, hardware
  cursor, colormap hardware).

The recording is the /dev/draw protocol plus the console's direct writes. A
replayer that feeds these records through the same devdraw and libmemdraw
gets the same screen bytes.
