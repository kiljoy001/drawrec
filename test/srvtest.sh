#!/bin/sh
# Start devsrv/drawsrv headless, run the 9P test, quit, and check that the
# recorded session replays to the same screenshots.
#
# Scratch output goes under ../.scratch/srvtest; everything stays in the repo.

set -e

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(dirname -- "$DIR")
RUN=$ROOT/.scratch/srvtest/run.$$
SERVER=$ROOT/devsrv/drawsrv
REPLAY=$ROOT/replay/drawreplay

mkdir -p "$RUN/shots" "$RUN/replay"
cd "$RUN"

pid=
cleanup() {
	if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
		kill "$pid" 2>/dev/null || true
	fi
}
trap cleanup EXIT

if [ ! -x "$SERVER" ]; then
	echo "srvtest: $SERVER is missing; run make -C devsrv CONF=null" >&2
	exit 1
fi

PORT=$(python3 -I -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')

fail=0
if "$SERVER" -a "0.0.0.0:$PORT" >wildcard.out 2>&1; then
	echo "FAIL wildcard address refused"
	fail=1
elif grep -q "refusing wildcard" wildcard.out; then
	echo "PASS wildcard address refused"
else
	echo "FAIL wildcard address refused: no message"
	fail=1
fi

DRAWREC=log DRAWNULL_SIZE=640x480 DRAWNULL_CTL=ctl \
	"$SERVER" -a "127.0.0.1:$PORT" -v >server.out 2>&1 &
pid=$!

i=0
while [ ! -p ctl ] && [ $i -lt 300 ]; do
	sleep 0.05
	i=$((i+1))
done
if [ -p ctl ]; then
	echo "PASS drawsrv started"
else
	echo "FAIL drawsrv started"
	exit 1
fi
sleep 0.3

pyok=1
python3 -I "$DIR/srvtest.py" --host 127.0.0.1 --port "$PORT" \
	--ctl "$RUN/ctl" --shots "$RUN/shots" || pyok=0
[ $pyok -eq 1 ] || fail=1
if kill -0 "$pid" 2>/dev/null; then
	printf 'quit\n' > ctl
	i=0
	while kill -0 "$pid" 2>/dev/null && [ $i -lt 300 ]; do
		sleep 0.05
		i=$((i+1))
	done
fi
if kill -0 "$pid" 2>/dev/null; then
	echo "FAIL drawsrv quit: still running"
	kill "$pid" 2>/dev/null || true
	st=1
else
	st=0
	wait "$pid" || st=$?
fi
pid=
if [ $st -eq 0 ]; then
	echo "PASS drawsrv quit: exit 0"
else
	echo "FAIL drawsrv quit: exit $st"
	fail=1
fi

# ---- c. exactness: replay the recorded session --------------------------

if [ -f log ] && [ -x "$REPLAY" ]; then
	nlive=$(ls shots/*.ppm 2>/dev/null | wc -l)
	if [ "$nlive" -gt 0 ] && "$REPLAY" -m replay log; then
		nrep=$(ls replay/*.ppm 2>/dev/null | wc -l)
		if [ "$nlive" = "$nrep" ]; then
			echo "PASS 9P still count $nlive"
		else
			echo "FAIL 9P still count live=$nlive replay=$nrep"
			fail=1
		fi
		for f in shots/*.ppm; do
			b=$(basename "$f")
			if [ -f "replay/$b" ] && cmp -s "$f" "replay/$b"; then
				echo "PASS 9P still $b identical"
			else
				echo "FAIL 9P still $b differs or missing"
				fail=1
			fi
		done
	else
		echo "FAIL 9P replay"
		fail=1
	fi
else
	echo "FAIL 9P exactness: no log or replay binary"
	fail=1
fi

if [ $fail -eq 0 ]; then
	echo "PASS all"
	exit 0
fi
echo "FAIL all"
exit 1
