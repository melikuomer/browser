#!/usr/bin/env bash
# Runs the real Speedometer 3.1 runner (tests/fixtures/speedometer, served on loopback) once per
# workload in tests/site_probe.c -- the browser core's own load path (#67: orchestration in C,
# the host platform's HTTP client) -- and prints one line per workload: how many of its steps
# finished and the runner's total. Host numbers come from an -O1 -g build like the host suites:
# they say whether a workload runs, not how fast the phone is. (The m18 version drove the Java
# SiteProbe; it is in tests/measure/speedometer-suites-m18.sh.)
#   tests/measure/speedometer-suites.sh [suite ...]     (default: the 20 scored workloads)
set -uo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
PORT=${PORT:-8031}
STEPS=${STEPS:-400}
SUITE_TIMEOUT=${SUITE_TIMEOUT:-180}
if ! curl -s -o /dev/null "http://127.0.0.1:$PORT/index.html"; then
    (cd "$ROOT/tests/fixtures/speedometer" && exec timeout 7200 python3 -m http.server "$PORT" --bind 127.0.0.1 >/dev/null 2>&1) &
    sleep 1
fi
timeout 900 "$ROOT/tests/build-site-probe.sh"
SUITES=("$@")
if [ ${#SUITES[@]} -eq 0 ]; then
    SUITES=(TodoMVC-JavaScript-ES5 TodoMVC-JavaScript-ES6-Webpack-Complex-DOM TodoMVC-WebComponents TodoMVC-React-Complex-DOM
            TodoMVC-React-Redux TodoMVC-Backbone TodoMVC-Angular-Complex-DOM TodoMVC-Vue TodoMVC-jQuery TodoMVC-Preact-Complex-DOM
            TodoMVC-Svelte-Complex-DOM TodoMVC-Lit-Complex-DOM NewsSite-Next NewsSite-Nuxt Editor-CodeMirror Editor-TipTap
            Charts-observable-plot Charts-chartjs React-Stockcharts-SVG Perf-Dashboard)
fi
# One line of state: steps finished of steps, whether the runner finished, its total, and the
# step it is on.
EVAL='(function () { var c = globalThis.benchmarkClient; if (!c) return "no client"; var r = c._measuredValuesList[0];
 return "finished " + c._finishedTestCount + "/" + c.stepCount + " done " + c._hasResults + " total " + (r ? r.total.toFixed(1) : "-")
 + " at " + document.getElementById("info-label").textContent; })()'
for suite in "${SUITES[@]}"; do
    # SCRIPT_CACHE=<dir>: the app's bytecode cache (#63) there; a second run reads it back.
    out=$(timeout "$SUITE_TIMEOUT" "$ROOT/out/host/site_probe" --prelude "$ROOT/src/js/prelude.js" --run-ms $((SUITE_TIMEOUT * 1000 - 5000)) \
        --until 'globalThis.benchmarkClient !== undefined && benchmarkClient._hasResults === true' --eval "$EVAL" \
        ${SCRIPT_CACHE:+--script-cache $SCRIPT_CACHE} "http://127.0.0.1:$PORT/index.html?startAutomatically&iterationCount=1&suites=$suite" 2>&1)
    status=$?
    end=$(printf '%s\n' "$out" | grep '\[end\]' | sed 's/.*\[end\] //')
    first_error=$(printf '%s\n' "$out" | grep -m1 -E 'Uncaught|Error|missing web API|not loaded' | cut -c1-200)
    [ $status -ne 0 ] && end="exit $status${end:+ $end}"
    echo "== $suite | ${end:-no state} | ${first_error:-no error}"
    printf "%s\n" "$out" | grep "\[presents\]" | sed "s/^/   /"
    printf '%s\n' "$out" | grep -E 'Uncaught|Error|missing web API|not loaded' | sort | uniq -c | sort -rn | head -8 | sed 's/^/   /'
done
