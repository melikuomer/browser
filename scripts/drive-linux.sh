#!/usr/bin/env bash
# Drives one Linux browser (#90's skin) under Xvfb from a shell, for investigations (#93): start it
# on URLs, run JavaScript in the active tab, run commands, read the console, take screenshots.
# State lives in $DRIVE (default /tmp/drive): the profile, the trace, the console file, the
# control FIFO and the pid.
#   scripts/drive-linux.sh start [--binary PATH] [--size WxH] [--alsa-file] URL...
#       --alsa-file: ALSA's "default" becomes a file plugin over the null device (through the
#       profile's $XDG_CONFIG_HOME/alsa/asoundrc, which alsa-lib reads), so the samples the browser
#       hands ALSA land in $DRIVE/audio.raw (float, interleaved) for a VM without a sound card.
#   scripts/drive-linux.sh js 'JavaScript'        a console line; prints what the console gained
#   scripts/drive-linux.sh cmd NAME [ARGUMENT]    a command (navigate, tab.new, about.media...)
#   scripts/drive-linux.sh console                the active tab's whole console text
#   scripts/drive-linux.sh grab OUT.png [X Y W H]  a screenshot (the whole window by default)
#   scripts/drive-linux.sh input ARGUMENTS...      tests/linux_input.c into the window: click X Y,
#                                                  key NAME, type TEXT, wheel down COUNT
#   scripts/drive-linux.sh stop
# Lines go through the browser's own console, so what a page sees is what a user typing in the
# console panel would cause: nothing here reaches into the core another way.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DRIVE=${DRIVE:-/tmp/drive}
# The display: $LINUX_DISPLAY if set, else the one `start` took for itself (scripts/xvfb-private.sh,
# the first free one from :100; written to $DRIVE/display and stopped by `stop`).
DISPLAY_NAME=${LINUX_DISPLAY:-$(cat "$DRIVE/display" 2> /dev/null)}
export DISPLAY=$DISPLAY_NAME
action=${1:-}
shift || true
case $action in
start)
    BINARY=$ROOT/out/browser-dev-linux
    SIZE=1100x800
    while [ $# -gt 0 ]; do
        case $1 in
        --binary) BINARY=$2; shift 2 ;;
        --size) SIZE=$2; shift 2 ;;
        --alsa-file) ALSA_FILE=1; shift ;;
        *) break ;;
        esac
    done
    [ -f "$DRIVE/pid" ] && kill -TERM "$(cat "$DRIVE/pid")" 2> /dev/null
    [ -f "$DRIVE/xvfb.pid" ] && kill "$(cat "$DRIVE/xvfb.pid")" 2> /dev/null
    rm -rf "$DRIVE"
    mkdir -p "$DRIVE/profile" "$ROOT/out/linux"
    DISPLAY_NAME=${LINUX_DISPLAY:-}
    GRAB=$ROOT/out/linux/linux_grab
    if [ ! -x "$GRAB" ] || [ "$ROOT/tests/linux_grab.c" -nt "$GRAB" ]; then
        source "$HOME/tools/env.sh"
        source "$ROOT/scripts/zig-cache.sh"
        timeout 120 cc -O1 -Wall -Wextra -Werror "$ROOT/tests/linux_grab.c" -lX11 -lz -o "$GRAB" || exit 1
    fi
    INPUT=$ROOT/out/linux/linux_input
    if [ ! -x "$INPUT" ] || [ "$ROOT/tests/linux_input.c" -nt "$INPUT" ]; then
        source "$HOME/tools/env.sh"
        source "$ROOT/scripts/zig-cache.sh"
        timeout 120 cc -O1 -Wall -Wextra -Werror "$ROOT/tests/linux_input.c" -lX11 -o "$INPUT" || exit 1
    fi
    if [ -z "$DISPLAY_NAME" ]; then
        source "$ROOT/scripts/xvfb-private.sh"
        start_private_xvfb "$DRIVE/xvfb.log" || { echo "drive-linux: no free display in :100..:199" >&2; exit 1; }
        echo "$XVFB_PID" > "$DRIVE/xvfb.pid"
    else
        SOCKET=/tmp/.X11-unix/X${DISPLAY_NAME#:}
        if [ ! -S "$SOCKET" ]; then
            Xvfb "$DISPLAY_NAME" -screen 0 1280x1024x24 -nolisten tcp > "$DRIVE/xvfb.log" 2>&1 &
            echo $! > "$DRIVE/xvfb.pid"
            for _ in $(seq 50); do
                [ -S "$SOCKET" ] && break
                sleep 0.1
            done
        fi
    fi
    echo "$DISPLAY_NAME" > "$DRIVE/display"
    export DISPLAY=$DISPLAY_NAME
    mkfifo "$DRIVE/control"
    if [ -n "${ALSA_FILE:-}" ]; then
        mkdir -p "$DRIVE/profile/config/alsa"
        printf 'pcm.!default {\n    type file\n    slave.pcm "null"\n    file "%s"\n    format "raw"\n}\n' "$DRIVE/audio.raw" \
            > "$DRIVE/profile/config/alsa/asoundrc"
    fi
    export XDG_DATA_HOME=$DRIVE/profile/data XDG_CACHE_HOME=$DRIVE/profile/cache XDG_CONFIG_HOME=$DRIVE/profile/config
    "$BINARY" --trace --size "$SIZE" --console-file "$DRIVE/console.txt" --control "$DRIVE/control" "$@" 2> "$DRIVE/trace.log" &
    echo $! > "$DRIVE/pid"
    echo "$SIZE" > "$DRIVE/size"
    echo "started pid $(cat "$DRIVE/pid") on display $DISPLAY_NAME in $DRIVE"
    ;;
js)
    before=$(wc -c < "$DRIVE/console.txt" 2> /dev/null || echo 0)
    printf '%s\n' "$1" > "$DRIVE/control"
    for _ in $(seq 50); do
        sleep 0.1
        now=$(wc -c < "$DRIVE/console.txt" 2> /dev/null || echo 0)
        [ "$now" != "$before" ] && break
    done
    sleep 0.2
    tail -c +$((before + 1)) "$DRIVE/console.txt" 2> /dev/null
    ;;
cmd)
    printf '> %s\n' "$*" > "$DRIVE/control"
    ;;
console)
    cat "$DRIVE/console.txt" 2> /dev/null
    ;;
grab)
    size=$(cat "$DRIVE/size")
    "$ROOT/out/linux/linux_grab" "$1" "${2:-0}" "${3:-0}" "${4:-${size%x*}}" "${5:-${size#*x}}" > /dev/null
    ;;
input)
    window=$(grep -m1 -o '^window 0x[0-9a-f]*' "$DRIVE/trace.log" | cut -d' ' -f2)
    "$ROOT/out/linux/linux_input" "$window" "$@"
    ;;
stop)
    [ -f "$DRIVE/pid" ] && kill -TERM "$(cat "$DRIVE/pid")" 2> /dev/null
    sleep 1
    [ -f "$DRIVE/xvfb.pid" ] && kill "$(cat "$DRIVE/xvfb.pid")" 2> /dev/null
    echo stopped
    ;;
*)
    sed -n '2,14p' "$0"
    exit 2
    ;;
esac
