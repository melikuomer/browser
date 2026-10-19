#!/usr/bin/env bash
# Mirror Speedometer 3.1 into tests/fixtures/speedometer: the runner plus the
# 20 workloads of the default suite (the ones in Chrome's baseline). Static
# files only. Pinned to the release/3.1 head so a re-run gives the same bytes.
#
# The mirror (~30 MB) is not committed: .gitignore keeps it out, this script
# and MANIFEST.txt are what the repo carries. Non-default workloads (the
# ES5-Complex, Svelte, Lit, ... variants) are left out; tests.mjs still lists
# them, the runner only loads the default-tagged ones.
set -euo pipefail

commit=1386415be8fef2f6b6bbdbe1828872471c5d802a
root="$(cd "$(dirname "$0")/.." && pwd)"
destination="$root/tests/fixtures/speedometer"
clone="$(mktemp -d)"
trap 'rm -rf "$clone"' EXIT

timeout 600 git clone -q --depth 1 --branch release/3.1 https://github.com/WebKit/Speedometer.git "$clone/src"
actual="$(git -C "$clone/src" rev-parse HEAD)"
if [ "$actual" != "$commit" ]; then
    echo "release/3.1 moved: $actual, expected $commit" >&2
    exit 1
fi

workloads=(
    todomvc/vanilla-examples/javascript-es5/dist
    todomvc/vanilla-examples/javascript-es6-webpack-complex/dist
    todomvc/vanilla-examples/javascript-web-components/dist
    todomvc/architecture-examples/react-complex/dist
    todomvc/architecture-examples/react-redux/dist
    todomvc/architecture-examples/backbone/dist
    todomvc/architecture-examples/angular-complex/dist
    todomvc/architecture-examples/vue/dist
    todomvc/architecture-examples/jquery/dist
    todomvc/architecture-examples/preact-complex/dist
    todomvc/architecture-examples/svelte-complex/dist
    todomvc/architecture-examples/lit-complex/dist
    newssite/news-next/dist
    newssite/news-nuxt/dist
    editors/dist
    charts/dist
    react-stockcharts/build
    perf.webkit.org/public
)

rm -rf "$destination"
mkdir -p "$destination/resources"
cp "$clone/src/index.html" "$clone/src/LICENSE" "$destination/"
# Runner: every top-level file in resources/ (modules, css, images) and its scripts/warmup dirs.
find "$clone/src/resources" -maxdepth 1 -type f -exec cp {} "$destination/resources/" \;
cp -r "$clone/src/resources/warmup" "$clone/src/resources/scripts" "$destination/resources/"
for workload in "${workloads[@]}"; do
    mkdir -p "$destination/resources/$workload"
    cp -r "$clone/src/resources/$workload/." "$destination/resources/$workload/"
done

{
    echo "Speedometer 3.1 mirror"
    echo "source: https://github.com/WebKit/Speedometer.git branch release/3.1"
    echo "commit: $commit ($(git -C "$clone/src" log -1 --format=%cd))"
    echo "mirrored: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "files: $(find "$destination" -type f | wc -l)"
    echo "bytes: $(du -sb "$destination" | cut -f1)"
} > "$destination/MANIFEST.txt"
cat "$destination/MANIFEST.txt"
