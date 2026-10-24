# Sourced, not run: start_private_xvfb LOG [Xvfb options...] starts an Xvfb of this caller's own on
# the first free display from :100 up and sets DISPLAY_NAME (":N") and XVFB_PID; returns 1 when
# none of :100..:199 could be had. Several workers share this VM, and a shared :99 let one worker's
# screenshot catch another's window (INBOX 2026-10-24 01:15). Xvfb takes /tmp/.X<N>-lock itself,
# so two callers racing for one number cannot both get it: the loser's Xvfb exits at once and the
# loser moves on. The caller stops it (kill "$XVFB_PID") when done.
start_private_xvfb() {
    local log=$1
    shift
    local number
    for number in $(seq 100 199); do
        [ -e "/tmp/.X$number-lock" ] && continue
        [ -e "/tmp/.X11-unix/X$number" ] && continue
        Xvfb ":$number" -screen 0 1280x1024x24 -nolisten tcp "$@" > "$log" 2>&1 &
        XVFB_PID=$!
        for _ in $(seq 50); do
            [ -S "/tmp/.X11-unix/X$number" ] && break
            kill -0 "$XVFB_PID" 2> /dev/null || break
            sleep 0.1
        done
        # Alive a moment after its socket appeared: the socket is its own, not a racer's.
        sleep 0.2
        if [ -S "/tmp/.X11-unix/X$number" ] && kill -0 "$XVFB_PID" 2> /dev/null; then
            DISPLAY_NAME=:$number
            return 0
        fi
        kill "$XVFB_PID" 2> /dev/null
        wait "$XVFB_PID" 2> /dev/null
        XVFB_PID=
    done
    return 1
}
