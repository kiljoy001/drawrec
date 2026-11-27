#!/bin/sh
# Record a scripted drawclient run under DRAWREC and check the log.
# Run from anywhere; scratch output goes under ../.scratch/rectest.

set -e

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(dirname -- "$DIR")
SCRATCH=$ROOT/.scratch/rectest
RUN=$SCRATCH/run.$$
SHOTS=shots

if [ ! -x "$ROOT/test/drawclient" ]; then
	echo "rectest: $ROOT/test/drawclient is missing; run make -C test CONF=null" >&2
	exit 1
fi

mkdir -p "$RUN/$SHOTS"
cd "$RUN"

DRAWREC=log DRAWNULL_SIZE=640x480 "$ROOT/test/drawclient" -d "$SHOTS" -w sent

exec python3 -I "$DIR/logcheck.py" log sent "$SHOTS"
