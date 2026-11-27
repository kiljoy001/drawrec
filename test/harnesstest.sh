#!/bin/sh
# Harness self-test on 127.0.0.1.  Scratch goes under ../.scratch/harnesstest.
set -e

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec python3 -I "$DIR/harnesstest.py"
