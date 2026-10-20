#!/usr/bin/env bash
# Host PGO reproduction for the vendored QuickJS-ng (queue item #51 a): the same micro.js loops
# under a plain -O2 build and a -fprofile-instr-use build trained on micro.js WITHOUT the
# held-out loops, interleaved rounds, min of the rounds per loop.
#   reports/js-engine/bench/pgo.sh [rounds=3]
# Compiler: the NDK's clang 21 (the APK's compiler) targeting x86_64-linux-gnu. The host has
# no clang profile runtime for glibc; the NDK's x86_64-android one links once two bionic
# symbols are shimmed (pgo_shim.c: __errno, __sF). It only writes the .profraw at exit;
# any runtime warning would go through the shimmed stderr and crash (none were seen).
# QuickJS is built privately under /tmp/m12-pgo (vendored sources read, never written).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
QJS=$ROOT/vendor/quickjs-ng
NDK=${NDK:-$HOME/tools/android-sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64}
CC="$NDK/bin/clang --target=x86_64-unknown-linux-gnu"
PROFDATA=$NDK/bin/llvm-profdata
RUNTIME=$NDK/lib/clang/21/lib/linux/libclang_rt.profile-x86_64-android.a
BUILD=/tmp/m12-pgo
ROUNDS=${1:-3}
HELD_OUT='["array_map_filter_reduce","string_replace_regex","call_small_function","numeric_float_loop"]'
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
mkdir -p "$BUILD/plain" "$BUILD/gen" "$BUILD/use"

build() {  # build <dir> <extra flags>
    local dir=$1
    shift
    for name in quickjs libregexp libunicode dtoa; do
        timeout 600 $CC -O2 $DEFINES "$@" -w -c "$QJS/$name.c" -o "$dir/$name.o"
    done
    timeout 600 $CC -O2 $DEFINES "$@" -w -I"$QJS" -c "$HERE/qjs_bench.c" -o "$dir/qjs_bench.o"
    timeout 600 /usr/bin/gcc -O2 -c "$HERE/pgo_shim.c" -o "$dir/shim.o"
    timeout 600 /usr/bin/gcc "$dir"/qjs_bench.o "$dir"/quickjs.o "$dir"/libregexp.o "$dir"/libunicode.o "$dir"/dtoa.o "$dir/shim.o" \
        -Wl,-u,__llvm_profile_runtime "$RUNTIME" -lm -lpthread -o "$dir/qjs_bench"
}

echo "host: $(uname -m), $(nproc) cores, load $(cut -d' ' -f1-3 /proc/loadavg), cc: $($NDK/bin/clang --version | head -1)"
echo "held out of training: $HELD_OUT"
build "$BUILD/plain"
build "$BUILD/gen" -fprofile-instr-generate
{ echo "var ENGINE = \"train\"; var SKIP = $HELD_OUT;"; cat "$HERE/micro.js"; } > "$BUILD/train.js"
rm -f "$BUILD"/train-*.profraw
LLVM_PROFILE_FILE="$BUILD/train-%p.profraw" timeout 1800 "$BUILD/gen/qjs_bench" run "$BUILD/train.js" > "$BUILD/train.jsonl"
echo "training loops run: $(wc -l < "$BUILD/train.jsonl")"
"$PROFDATA" merge -o "$BUILD/merged.profdata" "$BUILD"/train-*.profraw
build "$BUILD/use" -fprofile-instr-use="$BUILD/merged.profdata" -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date
for variant in plain use; do
    { echo "var ENGINE = \"$variant\";"; cat "$HERE/micro.js"; } > "$BUILD/micro-$variant.js"
done
out=$BUILD/pgo.jsonl
: > "$out"
for round in $(seq 1 "$ROUNDS"); do
    for variant in plain use; do
        timeout 1800 "$BUILD/$variant/qjs_bench" run "$BUILD/micro-$variant.js" | sed "s/^{/{\"round\":$round,/" >> "$out"
    done
done
python3 -I - "$out" "$HELD_OUT" <<'PY'
import json, math, sys
rows = [json.loads(line) for line in open(sys.argv[1])]
held = set(json.loads(sys.argv[2]))
best = {}
for row in rows:
    key = (row["engine"], row["name"])
    best[key] = min(best.get(key, float("inf")), row["warm_us"])
names = sorted({row["name"] for row in rows}, key=lambda n: (n in held, n))
print("%-26s %-9s %12s %12s %8s" % ("loop", "set", "plain us", "pgo us", "speedup"))
groups = {"trained": [], "held-out": []}
for name in names:
    plain = best[("plain", name)]
    pgo = best[("use", name)]
    group = "held-out" if name in held else "trained"
    groups[group].append(plain / pgo)
    print("%-26s %-9s %12.4f %12.4f %7.3fx" % (name, group, plain, pgo, plain / pgo))
for group, ratios in groups.items():
    print("geomean %-9s %.3fx over %d loops (min %.3f, max %.3f)" % (group, math.exp(sum(map(math.log, ratios)) / len(ratios)), len(ratios), min(ratios), max(ratios)))
PY
