#!/bin/sh
# Exactness test for drawrec: record a live session with gui-null, replay
# it, and require byte-identical screenshots.  Also drives the interactive
# client through the control FIFO, and checks the -t/-r frame rule.
#
# Run from anywhere; scratch output goes under ../.scratch/exacttest.

set -e

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(dirname -- "$DIR")
SCRATCH=$ROOT/.scratch/exacttest
RUN=$SCRATCH/run.$$
CLIENT=$ROOT/test/drawclient
REPLAY=$ROOT/replay/drawreplay

mkdir -p "$RUN/live" "$RUN/replay" "$RUN/replay2" "$RUN/frames"
cd "$RUN"

fail=0
pid=
pass() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=1; }
send() {
	if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
		printf '%s\n' "$1" > ctl
	fi
}
cleanup() {
	if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
		kill "$pid" 2>/dev/null || true
	fi
}
trap cleanup EXIT
waitfile() {
	f=$1
	i=0
	while [ ! -f "$f" ] && [ $i -lt 300 ]; do
		sleep 0.05
		i=$((i+1))
	done
	[ -f "$f" ]
}

if [ ! -x "$CLIENT" ]; then
	echo "exacttest: $CLIENT is missing; run make -C test CONF=null" >&2
	exit 1
fi
if [ ! -x "$REPLAY" ]; then
	echo "exacttest: $REPLAY is missing; run make -C replay CONF=null" >&2
	exit 1
fi

# ---- a. scripted session ------------------------------------------------

if DRAWREC=log "$CLIENT" -d live -s 5; then
	pass "scripted client ran"
else
	bad "scripted client ran"
fi

"$REPLAY" -m replay log
nlive=$(ls live/shot-*.ppm 2>/dev/null | wc -l)
nreplay=$(ls replay/*.ppm 2>/dev/null | wc -l)
if [ "$nlive" -gt 0 ] && [ "$nlive" = "$nreplay" ]; then
	pass "scripted still count $nlive"
else
	bad "scripted still count live=$nlive replay=$nreplay"
fi
if [ "$nlive" -gt 0 ]; then
	for f in live/shot-*.ppm; do
		b=$(basename "$f")
		if [ -f "replay/$b" ] && cmp -s "$f" "replay/$b"; then
			pass "scripted still $b identical"
		else
			bad "scripted still $b differs or missing"
		fi
	done
fi

if "$REPLAY" -c -t 9999 -o canvas.ppm log; then
	h=$(sed -n '2p' canvas.ppm)
	if [ "$h" = "1024 768" ]; then
		pass "canvas still is 1024 768 ($h)"
	else
		bad "canvas still size is $h, expected 1024 768"
	fi
else
	bad "canvas still"
fi

# ---- b. interactive session through the control FIFO --------------------

DRAWREC=log2 DRAWNULL_CTL=ctl "$CLIENT" -i >client.out 2>&1 &
pid=$!

i=0
while [ ! -p ctl ] && [ $i -lt 300 ]; do
	sleep 0.05
	i=$((i+1))
done
if [ -p ctl ]; then
	pass "control FIFO appeared"
else
	bad "control FIFO appeared"
	kill "$pid" 2>/dev/null || true
	wait "$pid" 2>/dev/null || true
	pid=
fi

if [ -p ctl ]; then
	sleep 0.2
	send "mouse 100 100 1"
	send "mouse 150 120 1"
	send "mouse 220 160 0"
	send "key a"
	send "key 0x42"
	send "keyname enter"
	sleep 0.3
	send "shot live/int-01.ppm"
	if waitfile live/int-01.ppm; then
		pass "interactive shot 1"
	else
		bad "interactive shot 1"
	fi

	send "resize 700 500"
	sleep 0.5
	send "mouse 300 200 1"
	send "mouse 350 240 1"
	send "mouse 400 280 0"
	send "key c"
	send "key 0x44"
	send "keyname enter"
	sleep 0.3
	send "shot live/int-02.ppm"
	if waitfile live/int-02.ppm; then
		pass "interactive shot 2"
	else
		bad "interactive shot 2"
	fi

	send "quit"
	i=0
	while kill -0 "$pid" 2>/dev/null && [ $i -lt 300 ]; do
		sleep 0.05
		i=$((i+1))
	done
	if kill -0 "$pid" 2>/dev/null; then
		bad "interactive client exited"
		kill "$pid" 2>/dev/null || true
	else
		pass "interactive client exited"
	fi
	wait "$pid" 2>/dev/null || true
	pid=

	if [ -f live/int-01.ppm ] && [ -f live/int-02.ppm ] \
	&& ! cmp -s live/int-01.ppm live/int-02.ppm; then
		pass "interactive shots differ"
	else
		bad "interactive shots differ"
	fi

	"$REPLAY" -m replay2 log2
	for f in live/int-*.ppm; do
		b=$(basename "$f")
		if [ -f "replay2/$b" ] && cmp -s "$f" "replay2/$b"; then
			pass "interactive still $b identical"
		else
			bad "interactive still $b differs or missing"
		fi
	done
fi

# ---- c. -t and -r use the same time rule -------------------------------

"$REPLAY" -r 20 -o frames/f%04d.ppm log
"$REPLAY" -t 0.1 -o still.ppm log
if [ -f frames/f0002.ppm ] && cmp -s frames/f0002.ppm still.ppm; then
	pass "t/r agree at 0.1 (frame 2 at 20 fps)"
else
	bad "t/r disagree at 0.1 (frame 2 at 20 fps)"
fi

if [ "$fail" -eq 0 ]; then
	echo "PASS all"
	exit 0
fi
echo "FAIL all"
exit 1
