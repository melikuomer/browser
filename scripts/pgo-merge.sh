#!/usr/bin/env bash
# Merges the .profraw files the owner exported from the pgo-gen APK (named
# browser-<source id>.profraw by the app) into out/pgo/<source id>.profdata, and records the
# source id next to it for scripts/build.sh --pgo-use, which refuses a profile of other sources.
#   scripts/pgo-merge.sh <file.profraw> [more.profraw ...]
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LLVM=$ANDROID_HOME/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64/bin
[ $# -ge 1 ] || { echo "usage: $0 <file.profraw> ..." >&2; exit 2; }
id=
for file in "$@"; do
    name=$(basename "$file")
    this=${name#browser-}
    this=${this%.profraw}
    if [ "$this" = "$name" ] || [ -z "$this" ]; then
        echo "$file: not a browser-<source id>.profraw export" >&2
        exit 3
    fi
    if [ -n "$id" ] && [ "$this" != "$id" ]; then
        echo "$file: from sources $this, the others are from $id; merge one build's profiles only" >&2
        exit 3
    fi
    id=$this
done
mkdir -p "$ROOT/out/pgo"
timeout 600 "$LLVM/llvm-profdata" merge -o "$ROOT/out/pgo/$id.profdata" "$@"
echo "$id" > "$ROOT/out/pgo/$id.profdata.source-id"
timeout 120 "$LLVM/llvm-profdata" show "$ROOT/out/pgo/$id.profdata" | head -5
echo "out/pgo/$id.profdata (sources $id): scripts/build.sh --pgo-use out/pgo/$id.profdata"
