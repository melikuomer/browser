#!/usr/bin/env bash
# #165: one run of a proto browser binary with a private Xvfb and profile.
#   run.sh BINARY URL SECONDS NAME [K=V env...]   -> out/turnstile-replay/runs/NAME/{out.log,console.txt}
set -u
HERE=$(cd "$(dirname "$0")/../../.." && pwd)/out/turnstile-replay
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
BINARY=$1; URL=$2; SECONDS_TOTAL=$3; NAME=$4; shift 4
P=$HERE/runs/$NAME
rm -rf "$P"; mkdir -p "$P"
source "$ROOT/scripts/xvfb-private.sh"
start_private_xvfb "$P/xvfb.log" || { echo "no display"; exit 1; }
env "$@" HOME="$P" DISPLAY="$DISPLAY_NAME" XDG_DATA_HOME="$P" XDG_CONFIG_HOME="$P" XDG_CACHE_HOME="$P" \
    timeout "$SECONDS_TOTAL" "$BINARY" --trace --size 1100x800 --console-file "$P/console.txt" "$URL" > "$P/out.log" 2>&1
echo "exit $?" >> "$P/out.log"
kill "$XVFB_PID" 2>/dev/null
wait "$XVFB_PID" 2>/dev/null
