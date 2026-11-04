#!/usr/bin/env bash
# Runs the Linux skin (#90) under Xvfb, waits for the page to load, and saves a PNG of the
# window: the "look at a page on this VM" loop.
#   scripts/run-linux-xvfb.sh [options] [URL...]
#     --binary PATH     default out/browser-dev-linux (scripts/build-linux.sh)
#     --out PNG         default out/linux/screen.png
#     --size WxH        window in device px, default 1100x800
#     --profile DIR     XDG data/cache/config under DIR (kept); default a fresh out/linux/profile.XXXXXX
#     --timeout S       give up waiting for the load after S seconds (default 30)
#     --settle S        after the load looks done, wait S seconds and check it still is (default 1)
#     --wait-title T    also wait until the active tab's title starts with T
#     --keep-running    leave the browser running (prints its pid) instead of stopping it
# Xvfb runs on $LINUX_DISPLAY when that is set: started here (1280x1024x24, no TCP) when nothing
# listens there, stopped again at the end unless it was already running. Unset, this run starts its
# own on the first free display from :100 (scripts/xvfb-private.sh) and stops it at the end; with
# --keep-running it is left running and named in the pid line ("xvfb N"). The PNG comes from
# out/linux/linux_grab (tests/linux_grab.c; xwd is not installed here). The browser runs with
# --trace; the trace is PROFILE/trace.log, and its last chrome line says what loaded.
# Exit status: 0 loaded and grabbed, 1 timeout or grab failure, 2 the browser died.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BINARY=$ROOT/out/browser-dev-linux
OUT=$ROOT/out/linux/screen.png
SIZE=1100x800
PROFILE=
TIMEOUT=30
SETTLE=1
KEEP=0
WAIT_TITLE=
DISPLAY_NAME=${LINUX_DISPLAY:-}
URLS=()
while [ $# -gt 0 ]; do
    case $1 in
    --binary) BINARY=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --size) SIZE=$2; shift 2 ;;
    --profile) PROFILE=$2; shift 2 ;;
    --timeout) TIMEOUT=$2; shift 2 ;;
    --settle) SETTLE=$2; shift 2 ;;
    --wait-title) WAIT_TITLE=$2; shift 2 ;;
    --keep-running) KEEP=1; shift ;;
    -*) echo "run-linux-xvfb: unknown option $1" >&2; exit 2 ;;
    *) URLS+=("$1"); shift ;;
    esac
done
WIDTH=${SIZE%x*}
HEIGHT=${SIZE#*x}
mkdir -p "$ROOT/out/linux" "$(dirname "$OUT")"
GRAB=$ROOT/out/linux/linux_grab
if [ ! -x "$GRAB" ] || [ "$ROOT/tests/linux_grab.c" -nt "$GRAB" ]; then
    source "$HOME/tools/env.sh"
    source "$ROOT/scripts/zig-cache.sh"
    timeout 120 cc -O1 -Wall -Wextra -Werror "$ROOT/tests/linux_grab.c" -lX11 -lz -o "$GRAB" || exit 1
fi
XVFB_PID=
if [ -z "$DISPLAY_NAME" ]; then
    source "$ROOT/scripts/xvfb-private.sh"
    if ! start_private_xvfb "$ROOT/out/linux/xvfb-private.log"; then
        echo "run-linux-xvfb: no free display in :100..:199" >&2
        exit 1
    fi
fi
export DISPLAY=$DISPLAY_NAME
SOCKET=/tmp/.X11-unix/X${DISPLAY_NAME#:}
if [ ! -S "$SOCKET" ]; then
    Xvfb "$DISPLAY_NAME" -screen 0 1280x1024x24 -nolisten tcp > "$ROOT/out/linux/xvfb-${DISPLAY_NAME#:}.log" 2>&1 &
    XVFB_PID=$!
    for _ in $(seq 50); do
        [ -S "$SOCKET" ] && break
        sleep 0.1
    done
    if [ ! -S "$SOCKET" ]; then
        echo "run-linux-xvfb: Xvfb did not start on $DISPLAY_NAME (see out/linux/xvfb-${DISPLAY_NAME#:}.log)" >&2
        exit 1
    fi
fi
stop_x() {
    if [ -n "$XVFB_PID" ]; then
        kill "$XVFB_PID" 2> /dev/null
        wait "$XVFB_PID" 2> /dev/null
    fi
}
if [ -z "$PROFILE" ]; then
    # Kept after the run (the trace is read afterwards), so under out/, which goes with the
    # worktree, rather than /tmp, which is RAM here and where these piled up unremoved.
    mkdir -p "$ROOT/out/linux"
    PROFILE=$(mktemp -d "$ROOT/out/linux/profile.XXXXXX")
fi
mkdir -p "$PROFILE"
export XDG_DATA_HOME=$PROFILE/data XDG_CACHE_HOME=$PROFILE/cache XDG_CONFIG_HOME=$PROFILE/config
TRACE=$PROFILE/trace.log
"$BINARY" --trace --size "$SIZE" "${URLS[@]}" 2> "$TRACE" &
PID=$!
# Loaded: the last chrome line names a URL and is not loading, and a paint came after it.
loaded() {
    local last_chrome last_paint
    last_chrome=$(grep -n '^chrome ' "$TRACE" | tail -1)
    last_paint=$(grep -n '^paint ' "$TRACE" | tail -1 | cut -d: -f1)
    [ -n "$last_chrome" ] && [ -n "$last_paint" ] || return 1
    case $last_chrome in *" loading=0 "*) ;; *) return 1 ;; esac
    case $last_chrome in *" url= title="*) return 1 ;; esac
    if [ -n "$WAIT_TITLE" ]; then
        case $last_chrome in *" title=$WAIT_TITLE"*) ;; *) return 1 ;; esac
    fi
    [ "$last_paint" -gt "${last_chrome%%:*}" ]
}
status=1
deadline=$((SECONDS + TIMEOUT))
while [ $SECONDS -lt $deadline ]; do
    if ! kill -0 "$PID" 2> /dev/null; then
        wait "$PID"
        echo "run-linux-xvfb: the browser exited with status $? before loading (trace $TRACE)" >&2
        tail -5 "$TRACE" >&2
        stop_x
        exit 2
    fi
    if loaded; then
        sleep "$SETTLE"
        if loaded; then
            status=0
            break
        fi
    fi
    sleep 0.2
done
if [ $status -ne 0 ]; then
    echo "run-linux-xvfb: no finished load within ${TIMEOUT}s (trace $TRACE)" >&2
fi
"$GRAB" "$OUT" 0 0 "$WIDTH" "$HEIGHT" > /dev/null || status=1
if [ $KEEP -eq 1 ]; then
    echo "pid $PID display $DISPLAY_NAME profile $PROFILE${XVFB_PID:+ xvfb $XVFB_PID}"
else
    kill -TERM "$PID" 2> /dev/null
    for _ in $(seq 100); do
        kill -0 "$PID" 2> /dev/null || break
        sleep 0.1
    done
    if kill -0 "$PID" 2> /dev/null; then
        echo "run-linux-xvfb: the browser did not stop within 10 s of SIGTERM" >&2
        kill -KILL "$PID" 2> /dev/null
        status=1
    fi
    wait "$PID" 2> /dev/null
    exit_status=$?
    [ "$exit_status" -eq 0 ] || { echo "run-linux-xvfb: browser exit status $exit_status" >&2; status=2; }
    stop_x
fi
echo "trace $TRACE"
echo "png $OUT"
grep '^chrome ' "$TRACE" | tail -1
exit $status
