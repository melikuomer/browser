#!/usr/bin/env bash
# Regenerates tests/fixtures/profiles/m24 with m24's own code (commit 4a9ef7e): its session.c,
# cookie.c and page_store.c, taken from git, with tests/make_m24_profile.c as the driver. Run
# once; the output is committed. Rerunning should give the same bytes (fixed clock).
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
REV=4a9ef7e
WORK=$(mktemp -d /tmp/m24-profile-XXXXXX)
trap 'rm -rf "$WORK"' EXIT
git -C "$ROOT" archive "$REV" src/c | tar -x -C "$WORK"
C=$WORK/src/c
timeout 300 cc -O1 -g -D_GNU_SOURCE -funsigned-char -I"$C" "$ROOT/tests/make_m24_profile.c" "$C/session.c" "$C/cookie.c" "$C/page_store.c" \
    "$C/file_io.c" "$C/arena.c" "$C/url.c" -lpthread -o "$WORK/make_m24_profile"
OUT=$ROOT/tests/fixtures/profiles/m24
rm -rf "$OUT"
mkdir -p "$OUT"
"$WORK/make_m24_profile" "$OUT"
(cd "$OUT" && find . -type f | sort | xargs sha256sum)
