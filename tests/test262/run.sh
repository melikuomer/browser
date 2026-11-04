#!/usr/bin/env bash
# The test262 subset QuickJS changes are checked against (#61). Builds upstream's
# run-test262 (and the quickjs-libc it needs) from a quickjs-ng checkout at the matching
# upstream commit, around the engine sources in a vendor-style directory, then runs the
# subset in ~/tools/test262-subset (scripts/test262-checkout.sh recreates it) with upstream's
# test262.conf feature list. Prints run-test262's summary; the failing tests go to
# <out>.errors so two runs can be diffed.
#   tests/test262/run.sh <quickjs-ng checkout> <engine dir> <out prefix>
set -euo pipefail
source "$HOME/tools/env.sh"
UPSTREAM=$1
ENGINE=$2
OUT=$(realpath -m "$3")
SUBSET=${TEST262:-$HOME/tools/test262-subset}
BUILD=$(mktemp -d)
trap 'rm -rf "$BUILD"' EXIT  # set -e exits early on a failed compile; the copy of the engine must still go
cp "$ENGINE"/*.c "$ENGINE"/*.h "$BUILD/"
cp "$UPSTREAM/run-test262.c" "$UPSTREAM/quickjs-libc.c" "$UPSTREAM/quickjs-libc.h" "$BUILD/"
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
timeout 900 cc -O2 $DEFINES -w -I"$BUILD" "$BUILD/run-test262.c" "$BUILD/quickjs-libc.c" "$BUILD/quickjs.c" "$BUILD/libregexp.c" \
    "$BUILD/libunicode.c" "$BUILD/dtoa.c" -lm -lpthread -ldl -o "$BUILD/run-test262"
# No known-errors file: every failure is printed, one line per test and mode.
sed -e "s#^harnessdir=.*#harnessdir=$SUBSET/harness#" -e "s#^testdir=.*#testdir=$SUBSET/test#" -e "s#^errorfile=.*##" \
    -e "s#^verbose=.*#verbose=yes#" "$UPSTREAM/test262.conf" > "$BUILD/test262.conf"
cd "$BUILD"
timeout 3600 ./run-test262 -c test262.conf -t "${THREADS:-2}" > "$OUT.out" 2>&1 || true
grep -a "^$SUBSET/test/" "$OUT.out" | sed "s#^$SUBSET/##" | sort > "$OUT.errors" || true
tail -3 "$OUT.out"
echo "error lines: $(grep -c . "$OUT.errors" || true) ($OUT.errors)"
