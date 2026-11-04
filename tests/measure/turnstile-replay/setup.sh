#!/usr/bin/env bash
# #165: the offline Turnstile replay. Copies src, scripts and vendor into out/turnstile-replay/tree,
# applies harness.diff there (never to the tree itself) and builds the Linux browser from that copy.
# The harness adds, behind environment variables only:
#   BROWSER_NET_RECORD=dir   every finished exchange to dir/NNNN.{meta,headers,body,request}, plus the
#                            wall-clock origin (dir/epoch), every JSContext's Math.random seed (dir/seeds)
#                            and every CSPRNG draw (dir/random). The live load itself is unchanged.
#   BROWSER_NET_REPLAY=dir   answers from those files, never the network; clock origin, seeds and random
#                            bytes replayed in order. Challenge URLs carry per-load tokens, so a record
#                            matches an exact URL first, else the same method and host with at most two
#                            differing path parts.
#   BROWSER_QUIT_AFTER_COUNT=n   exit after the n-th browser_run of >= 1 s core CPU.
#   "longrun cpu_ms=" lines on stderr: every browser_run of >= 100 ms core-thread CPU.
#   OPT="-O2 -DREPLAY_OPCOUNT" REPLAY_OPCOUNT_OUT=file: opcode and opcode-pair counts (opreport.py).
# A recording holds cookies and challenge tokens: keep it under out/, never commit it.
#   setup.sh [label, default replay]   OPT/STRIP as scripts/build-linux.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
WORK=$ROOT/out/turnstile-replay
mkdir -p "$WORK"
rm -rf "$WORK/tree"
mkdir -p "$WORK/tree/vendor"
cp -r "$ROOT/src" "$ROOT/scripts" "$WORK/tree/"
cp -r "$ROOT/vendor/quickjs-ng" "$ROOT/vendor/stb" "$WORK/tree/vendor/"
(cd "$WORK/tree" && patch -p1 -s < "$ROOT/tests/measure/turnstile-replay/harness.diff")
(cd "$WORK/tree" && scripts/build-linux.sh "${1:-replay}")
