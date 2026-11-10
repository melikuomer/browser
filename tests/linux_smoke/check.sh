#!/usr/bin/env bash
# linux_smoke (#90): the Linux skin end to end under Xvfb, through scripts/run-linux-xvfb.sh.
# Each case is one browser process; the checks read its --trace lines, its PNG
# (tests/linux_smoke/png_stats.py) and the local server's counters (server.py).
#   http_page       a page, its gzip+chunked sheet and script, a PNG and a streamed fetch() over
#                   plain HTTP: the script's title proves the script and the stream arrived whole
#   http_render     the PNG shows the sheet's red box and the image's blue square
#   http_keepalive  fewer connections than requests (and the server saw gzip and chunked)
#   https_page      the same page over TLS, trusting the test's own CA through SSL_CERT_FILE
#   https_untrusted the same server without that CA: refused, with OpenSSL's verify error
#   example_live    https://example.com/ from the internet (SKIP, said so, when offline)
#   websocket       ws:// and wss:// echo against tests/ws_server.py: both messages come back, the close
#                   handshake is clean (the wss one trusts the test's own CA through SSL_CERT_FILE)
#   websocket_untrusted  the same wss: without that CA: error, then close 1006 (a certificate is judged
#                   for a WebSocket as for a page)
#   tabs_restore    two tabs, SIGTERM, a restart with no URLs: both tabs come back
#   text_widths     ten wide Cyrillic, Greek and Armenian letters per line (site/scripts.html,
#                   DejaVu here): ten separate ink runs each, i.e. drawn at their own measured
#                   advances (#94; with an 'n' width for every letter past Latin they merged)
#   media           an H.264+AAC <video> through libavcodec: canPlayType says "probably",
#                   playback passes 0.5 s, and frames reach the screen
#   media_vp9, media_av1   the same page with a VP9+Opus WebM and an AV1 WebM (libdav1d)
#   audio_alsa      the H.264+AAC page with ALSA's null device as "default" (HOME/.asoundrc): the
#                   sink opens through ALSA, not the clock sink (a null device's timing is not a
#                   card's: this proves the calls, not the clock)
#   redirect        a 302 answered by the platform as it is, followed by the core
#   webp            a lossless WebP with alpha through the platform's decode_image (libavcodec)
#   no_shm          the page on an Xvfb without MIT-SHM: the XPutImage path draws it
#   input_*         synthetic X events (tests/linux_input.c) into one running browser: typing into
#                   a page's field, one caret on the text's line in a 44 px search-sized field and
#                   none left in the page once a click gives the URL field the keyboard (#102,
#                   tests/linux_smoke/caret_stats.py), the wheel, a link click, Alt+Left, Ctrl+L + typing + Enter,
#                   Ctrl+C to another client, Ctrl+V from another client, Ctrl+T, the palette,
#                   and closing the window as a window manager does (WM_DELETE_WINDOW)
#   LINUX_BINARY=path   test that binary instead of building out/browser-dev-linux
#   LINUX_DISPLAY=:N    Xvfb display (reused when something already listens there); unset, the suite
#                       starts its own on the first free display from :100 (scripts/xvfb-private.sh)
#   LINUX_SMOKE_OFFLINE=1  skip example_live (the one case that loads a live site)
#   KEEP=1              keep the work directory (PNGs, traces, server logs)
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
HERE=$ROOT/tests/linux_smoke
WORK=$(mktemp -d /tmp/browser-linux-smoke.XXXXXX)
DISPLAY_NAME=${LINUX_DISPLAY:-}
source "$ROOT/scripts/xvfb-private.sh"
passed=0
failed=0
skipped=0
pass() { echo "$1: PASS${2:+ ($2)}"; passed=$((passed + 1)); }
fail() { echo "$1: FAIL ($2)"; failed=$((failed + 1)); }
skip() { echo "$1: SKIP ($2)"; skipped=$((skipped + 1)); }
SERVER_PID=
XVFB_PID=
WS_PID=
WSS_PID=
finish() {
    [ -n "$WS_PID" ] && kill "$WS_PID" 2> /dev/null
    [ -n "$WSS_PID" ] && kill "$WSS_PID" 2> /dev/null
    [ -n "$SERVER_PID" ] && kill "$SERVER_PID" 2> /dev/null
    [ -n "$XVFB_PID" ] && kill "$XVFB_PID" 2> /dev/null
    wait 2> /dev/null
    if [ "${KEEP:-0}" = 1 ]; then echo "work directory kept: $WORK"; else rm -rf "$WORK"; fi
    echo "suite linux_smoke: passed $passed failed $failed skipped $skipped"
    [ "$failed" -eq 0 ]
    exit $?
}

BINARY=${LINUX_BINARY:-}
if [ -z "$BINARY" ]; then
    BINARY=$ROOT/out/browser-dev-linux
    if ! timeout 900 "$ROOT/scripts/build-linux.sh" dev > "$WORK/build.log" 2>&1; then
        tail -20 "$WORK/build.log"
        fail build "scripts/build-linux.sh failed"
        finish
    fi
fi
echo "(binary: $BINARY, $(stat -c %s "$BINARY") bytes; display ${DISPLAY_NAME:-a free one from :100}; $(openssl version))"

# A throwaway CA and a certificate for 127.0.0.1 and localhost signed by it.
TLS=$WORK/tls
mkdir -p "$TLS"
(
    cd "$TLS" || exit 1
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout ca.key -out ca.pem -days 2 \
        -subj "/CN=browser linux smoke CA" -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign" &&
        openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout server.key -out server.csr -subj "/CN=localhost" &&
        printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n' > server.ext &&
        openssl x509 -req -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial -out server.pem -days 2 -extfile server.ext
) > "$WORK/tls.log" 2>&1 || {
    fail certificates "openssl failed: $(tail -1 "$WORK/tls.log")"
    finish
}

mkdir -p "$WORK/state"
python3 "$HERE/server.py" "$HERE/site" "$ROOT/tests/fixtures/media" "$WORK/state" "$TLS/server.pem" "$TLS/server.key" > "$WORK/server.log" 2>&1 &
SERVER_PID=$!
for _ in $(seq 50); do
    [ -f "$WORK/state/ports" ] && break
    sleep 0.1
done
if [ ! -f "$WORK/state/ports" ]; then
    fail server "server.py did not start: $(tail -1 "$WORK/server.log")"
    finish
fi
read -r HTTP_PORT HTTPS_PORT < "$WORK/state/ports"

if [ -z "$DISPLAY_NAME" ]; then
    start_private_xvfb "$WORK/xvfb.log" || { fail xvfb "no free display in :100..:199"; finish; }
    echo "(display $DISPLAY_NAME: this run's own Xvfb)"
fi
export LINUX_DISPLAY=$DISPLAY_NAME
SOCKET=/tmp/.X11-unix/X${DISPLAY_NAME#:}
if [ ! -S "$SOCKET" ]; then
    Xvfb "$DISPLAY_NAME" -screen 0 1280x1024x24 -nolisten tcp > "$WORK/xvfb.log" 2>&1 &
    XVFB_PID=$!
    for _ in $(seq 50); do
        [ -S "$SOCKET" ] && break
        sleep 0.1
    done
fi

# run NAME [run-linux-xvfb options and URLs]: RUN_STATUS, RUN_TRACE, RUN_PNG, RUN_CHROME (last chrome line).
run() {
    local name=$1
    shift
    RUN_PNG=$WORK/$name.png
    timeout 120 "$ROOT/scripts/run-linux-xvfb.sh" --binary "$BINARY" --out "$RUN_PNG" --profile "${PROFILE:-$WORK/profile-$name}" "$@" \
        > "$WORK/$name.out" 2>&1
    RUN_STATUS=$?
    RUN_TRACE=$(grep '^trace ' "$WORK/$name.out" | cut -d' ' -f2)
    RUN_CHROME=$(grep '^chrome ' "${RUN_TRACE:-/dev/null}" 2> /dev/null | tail -1)
}
stat_of() {
    python3 -c "import json,sys; print(json.load(open('$WORK/state/stats.json'))['$1']['$2'])"
}
explain() {
    echo "  status $RUN_STATUS; last chrome: ${RUN_CHROME:-none}"
    tail -3 "$WORK/$1.out" | sed 's/^/  /'
}

# ---- plain HTTP ---------------------------------------------------------------------------------
run http --wait-title "Linux smoke ok" "http://127.0.0.1:$HTTP_PORT/index.html"
if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"title=Linux smoke ok 3000"* ]]; then
    pass http_page "title 'Linux smoke ok 3000': script and 3000-byte streamed body"
else
    fail http_page "wanted title 'Linux smoke ok 3000'"
    explain http
fi
# The sheet's 200x100 red box and the 40x40 blue image, at the window's scale 1 (Xvfb's 96 dpi).
read -r -a counts <<< "$(python3 "$HERE/png_stats.py" "$RUN_PNG" 0 74 1100 726 2> /dev/null)"
red=${counts[3]:-0}
blue=${counts[5]:-0}
if [ "$red" -ge 19000 ] && [ "$blue" -ge 1500 ]; then
    pass http_render "red $red px, blue $blue px"
else
    fail http_render "red $red px (want >= 19000), blue $blue px (want >= 1500); $RUN_PNG"
fi
connections=$(stat_of http connections)
requests=$(stat_of http requests)
gzipped=$(stat_of http gzip)
chunked=$(stat_of http chunked)
if [ "$requests" -ge 5 ] && [ "$connections" -lt "$requests" ] && [ "$gzipped" -ge 4 ] && [ "$chunked" -ge 3 ]; then
    pass http_keepalive "$requests requests on $connections connections, $gzipped gzip, $chunked chunked"
else
    fail http_keepalive "$requests requests on $connections connections, $gzipped gzip, $chunked chunked"
fi

# ---- HTTPS ----------------------------------------------------------------------------------------
SSL_CERT_FILE=$TLS/ca.pem run https --wait-title "Linux smoke ok" "https://127.0.0.1:$HTTPS_PORT/index.html"
https_requests=$(stat_of https requests)
https_connections=$(stat_of https connections)
if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"title=Linux smoke ok 3000"* ]] && grep -q 'connection=reused' "$RUN_TRACE"; then
    pass https_page "$https_requests requests on $https_connections TLS connections"
else
    fail https_page "wanted title 'Linux smoke ok 3000' and a reused connection"
    explain https
fi
run https_untrusted --wait-title "Could not load" "https://127.0.0.1:$HTTPS_PORT/index.html"
verify_error=$(grep -o 'error=SSLHandshakeException: certificate verify failed[^"]*' "${RUN_TRACE:-/dev/null}" | head -1)
if [ $RUN_STATUS -eq 0 ] && [ -n "$verify_error" ]; then
    pass https_untrusted "${verify_error#error=}"
else
    fail https_untrusted "wanted the error page and a certificate verify failure"
    explain https_untrusted
fi

# ---- WebSocket (#193) ----------------------------------------------------------------------------------
python3 "$ROOT/tests/ws_server.py" "$WORK/ws-port" > "$WORK/ws-server.log" 2>&1 &
WS_PID=$!
python3 "$ROOT/tests/ws_server.py" "$WORK/wss-port" --tls "$TLS/server.pem" "$TLS/server.key" > "$WORK/wss-server.log" 2>&1 &
WSS_PID=$!
for _ in $(seq 50); do
    [ -s "$WORK/ws-port" ] && [ -s "$WORK/wss-port" ] && break
    sleep 0.1
done
WS_PORT=$(cat "$WORK/ws-port" 2> /dev/null)
WSS_PORT=$(cat "$WORK/wss-port" 2> /dev/null)
if [ -z "$WS_PORT" ] || [ -z "$WSS_PORT" ]; then
    fail websocket "ws_server.py did not start: $(tail -1 "$WORK/ws-server.log")"
else
    SSL_CERT_FILE=$TLS/ca.pem run websocket --wait-title "WS done" "http://127.0.0.1:$HTTP_PORT/websocket.html?ws=$WS_PORT&wss=$WSS_PORT"
    if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"ws:hi ws"* ]] && [[ $RUN_CHROME == *"wss:hi wss"* ]] && [[ $RUN_CHROME == *"ws close 1000 true bye"* ]] &&
        [[ $RUN_CHROME == *"wss close 1000 true bye"* ]]; then
        pass websocket "ws and wss echo, clean close"
    else
        fail websocket "wanted both echoes and clean closes in the title"
        explain websocket
    fi
    run websocket_untrusted --wait-title "WS done" "http://127.0.0.1:$HTTP_PORT/websocket.html?only=wss&wss=$WSS_PORT"
    if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"wss error"* ]] && [[ $RUN_CHROME == *"wss close 1006 false"* ]]; then
        pass websocket_untrusted "error, close 1006 not clean"
    else
        fail websocket_untrusted "wanted error and close 1006 in the title"
        explain websocket_untrusted
    fi
fi

# ---- the internet ----------------------------------------------------------------------------------
if [ "${LINUX_SMOKE_OFFLINE:-0}" = 1 ]; then
    skip example_live "LINUX_SMOKE_OFFLINE=1"
elif timeout 10 curl -sS -o /dev/null https://example.com/ 2> /dev/null; then
    run example --wait-title "Example Domain" https://example.com/
    read -r -a counts <<< "$(python3 "$HERE/png_stats.py" "$RUN_PNG" 0 74 1100 726 2> /dev/null)"
    dark=${counts[7]:-0}
    if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"title=Example Domain"* ]] && [ "$dark" -ge 2000 ]; then
        pass example_live "title Example Domain, $dark text pixels"
    else
        fail example_live "wanted title Example Domain and >= 2000 text pixels (got $dark)"
        explain example
    fi
else
    skip example_live "https://example.com/ not reachable from this machine (curl, 10 s)"
fi

# ---- text past Latin (#94) ---------------------------------------------------------------------------
run text --wait-title "Scripts smoke" "http://127.0.0.1:$HTTP_PORT/scripts.html"
# Five lines 60 px apart (40 px text), under the 74 px chrome and the body's 8 px margin.
text_runs=""
text_ok=$RUN_STATUS
for line in 0 1 2 3 4; do
    read -r -a runs <<< "$(python3 "$HERE/text_runs.py" "$RUN_PNG" 0 $((82 + 60 * line)) 1100 60 2> /dev/null)"
    text_runs="$text_runs ${runs[1]:-?}"
    [ "${runs[1]:-0}" = 10 ] || text_ok=1
done
if [ "$text_ok" -eq 0 ]; then
    pass text_widths "ink runs per line:$text_runs (ш ж ω Մ, bold ш)"
else
    fail text_widths "ink runs per line:$text_runs, want 10 each (letters overlapping); $RUN_PNG"
    explain text
fi

# ---- tabs restore ----------------------------------------------------------------------------------
PROFILE=$WORK/profile-restore run restore_first --wait-title "Second page" "http://127.0.0.1:$HTTP_PORT/index.html" \
    "http://127.0.0.1:$HTTP_PORT/second.html"
first_status=$RUN_STATUS
first_chrome=$RUN_CHROME
PROFILE=$WORK/profile-restore run restore_second --wait-title "Second page"
if [ "$first_status" -eq 0 ] && [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"tabs=2 "* ]] && [[ $RUN_CHROME == *"labels=Linux smoke"*"|Second page"* ]]; then
    pass tabs_restore "$(echo "$RUN_CHROME" | grep -o 'tabs=2 active=[0-9]*') after SIGTERM and restart"
else
    fail tabs_restore "first run: status $first_status, ${first_chrome:-no chrome}; second run: status $RUN_STATUS, ${RUN_CHROME:-no chrome}"
fi

# ---- media through libavcodec --------------------------------------------------------------------------
run media --timeout 40 --wait-title "Media smoke playing" "http://127.0.0.1:$HTTP_PORT/media.html"
# The <video> box: 320x240 CSS px at the body's 8 px margin, under the 74 px chrome.
read -r -a counts <<< "$(python3 "$HERE/png_stats.py" "$RUN_PNG" 8 82 320 240 2> /dev/null)"
box_pixels=${counts[1]:-0}
box_black=${counts[11]:-0}
frames=$(grep -c '^video surface=' "${RUN_TRACE:-/dev/null}")
if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"title=Media smoke playing probably,"* ]] && [ "$frames" -ge 1 ] && [ "$box_pixels" -gt 0 ] &&
    [ "$box_black" -lt $((box_pixels / 2)) ]; then
    pass media "$(echo "$RUN_CHROME" | grep -o 'title=.*'); $((box_pixels - box_black)) of $box_pixels box pixels not black"
else
    fail media "wanted 'Media smoke playing probably,...', a video frame and a box not mostly black (black $box_black of $box_pixels)"
    explain media
fi

# ---- more codecs, ALSA, a redirect, WebP, the XPutImage path ----------------------------------------------
for clip in vp9-opus.webm av1.webm; do
    case $clip in vp9*) name=media_vp9 ;; *) name=media_av1 ;; esac
    run "$name" --timeout 40 --wait-title "Media smoke playing" "http://127.0.0.1:$HTTP_PORT/media.html?src=$clip"
    read -r -a counts <<< "$(python3 "$HERE/png_stats.py" "$RUN_PNG" 8 82 320 240 2> /dev/null)"
    box_pixels=${counts[1]:-0}
    box_black=${counts[11]:-0}
    frames=$(grep -c '^video surface=' "${RUN_TRACE:-/dev/null}")
    if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"title=Media smoke playing"* ]] && [ "$frames" -ge 1 ] && [ "$box_pixels" -gt 0 ] &&
        [ "$box_black" -lt $((box_pixels / 2)) ]; then
        pass "$name" "$clip: $(grep -m1 '^video surface=' "$RUN_TRACE"), $((box_pixels - box_black)) of $box_pixels box pixels not black"
    else
        fail "$name" "$clip: wanted playing, a frame and a box not mostly black (black $box_black of $box_pixels)"
        explain "$name"
    fi
done
mkdir -p "$WORK/alsa-home"
printf 'pcm.!default {\n    type null\n}\n' > "$WORK/alsa-home/.asoundrc"
HOME=$WORK/alsa-home run audio_alsa --timeout 40 --wait-title "Media smoke playing" "http://127.0.0.1:$HTTP_PORT/media.html"
sink=$(grep -m1 '^audio sink' "${RUN_TRACE:-/dev/null}")
if [ $RUN_STATUS -eq 0 ] && [[ $sink == *"ALSA default"* ]] && [[ $RUN_CHROME == *"title=Media smoke playing"* ]]; then
    pass audio_alsa "$sink"
else
    fail audio_alsa "wanted an ALSA sink and playing; sink: ${sink:-none}"
    explain audio_alsa
fi
run redirect --wait-title "Second page" "http://127.0.0.1:$HTTP_PORT/redirect"
if [ $RUN_STATUS -eq 0 ] && [[ $RUN_CHROME == *"url=http://127.0.0.1:$HTTP_PORT/second.html title=Second page"* ]] &&
    grep -q "GET http://127.0.0.1:$HTTP_PORT/redirect status=302" "$RUN_TRACE"; then
    pass redirect "302 from the platform, the core followed it to /second.html"
else
    fail redirect "wanted the 302 in the trace and /second.html shown"
    explain redirect
fi
run webp --wait-title "WebP page" "http://127.0.0.1:$HTTP_PORT/webp.html"
read -r -a counts <<< "$(python3 "$HERE/png_stats.py" "$RUN_PNG" 0 74 200 200 2> /dev/null)"
green=${counts[13]:-0}
pink=${counts[15]:-0}
if [ $RUN_STATUS -eq 0 ] && [ "$green" -ge 18000 ] && [ "$pink" -ge 18000 ]; then
    pass webp "green $green px, half-alpha red over white $pink px"
else
    fail webp "green $green px, pink $pink px (want >= 18000 each); $RUN_PNG"
fi
# A second Xvfb of its own, without MIT-SHM (start_private_xvfb sets DISPLAY_NAME and XVFB_PID:
# the main display's are kept aside and put back).
MAIN_DISPLAY=$DISPLAY_NAME
MAIN_XVFB_PID=$XVFB_PID
if ! start_private_xvfb "$WORK/xvfb-no-shm.log" -extension MIT-SHM; then
    skip no_shm "no free display in :100..:199"
else
    NO_SHM_DISPLAY=$DISPLAY_NAME
    NO_SHM_PID=$XVFB_PID
    DISPLAY_NAME=$MAIN_DISPLAY
    XVFB_PID=$MAIN_XVFB_PID
    LINUX_DISPLAY=$NO_SHM_DISPLAY run no_shm --wait-title "Linux smoke ok" "http://127.0.0.1:$HTTP_PORT/index.html"
    read -r -a counts <<< "$(python3 "$HERE/png_stats.py" "$RUN_PNG" 0 74 1100 726 2> /dev/null)"
    red=${counts[3]:-0}
    if [ $RUN_STATUS -eq 0 ] && grep -q '^image 1100x800 XPutImage' "$RUN_TRACE" && [ "$red" -ge 19000 ]; then
        pass no_shm "XPutImage path, red $red px"
    else
        fail no_shm "wanted the XPutImage path and the red box (red $red px)"
        explain no_shm
    fi
    kill "$NO_SHM_PID" 2> /dev/null
    wait "$NO_SHM_PID" 2> /dev/null
fi
DISPLAY_NAME=$MAIN_DISPLAY
XVFB_PID=$MAIN_XVFB_PID

# ---- input: synthetic X events (tests/linux_input.c) into one running browser ------------------------
INPUT=$ROOT/out/linux/linux_input
if [ ! -x "$INPUT" ] || [ "$ROOT/tests/linux_input.c" -nt "$INPUT" ]; then
    (source "$HOME/tools/env.sh" && timeout 120 cc -O1 -Wall -Wextra -Werror "$ROOT/tests/linux_input.c" -lX11 -o "$INPUT") > "$WORK/input-build.log" 2>&1
fi
INPUT_PROFILE=$WORK/profile-input
timeout 60 "$ROOT/scripts/run-linux-xvfb.sh" --binary "$BINARY" --out "$WORK/input.png" --profile "$INPUT_PROFILE" --keep-running \
    --wait-title "Input page" "http://127.0.0.1:$HTTP_PORT/input.html" > "$WORK/input.out" 2>&1
INPUT_PID=$(grep '^pid ' "$WORK/input.out" | awk '{print $2}')
TRACE=$INPUT_PROFILE/trace.log
WINDOW=$(grep -o '^window 0x[0-9a-f]*' "$TRACE" 2> /dev/null | head -1 | cut -d' ' -f2)
MARK=0
mark() { MARK=$(wc -l < "$TRACE"); }
# A trace line after the mark matching an extended regex, within seconds (default 10).
wait_for() {
    local deadline=$((SECONDS + ${2:-10}))
    while [ $SECONDS -lt $deadline ]; do
        tail -n +$((MARK + 1)) "$TRACE" | grep -q -E "$1" && return 0
        sleep 0.1
    done
    return 1
}
send() { DISPLAY=$DISPLAY_NAME "$INPUT" "$WINDOW" "$@"; }
last_seen() { grep '^chrome ' "$TRACE" | tail -1 | grep -o 'title=.*' | cut -c1-60; }
if [ -z "$INPUT_PID" ] || [ -z "$WINDOW" ] || [ ! -x "$INPUT" ]; then
    fail input "the browser did not come up for the input cases: $(tail -2 "$WORK/input.out" | tr '\n' ' ')"
else
    mark
    send click 100 209
    sleep 0.3
    send type abc
    if wait_for ' title=Typed abc'; then pass input_field "click on the <input>, typed abc, the page's input event set the title"; else fail input_field "no 'Typed abc' ($(last_seen))"; fi
    send key Escape
    # #102: the core draws the field's caret; the skin used to draw a second one beside it (the
    # Windows report: "double cursor dislocated"). #search is 400x44 at page 20,170, so 20,244 in
    # the window under the 74 px chrome; the region is its inside (border and a px of room left out).
    GRAB=$ROOT/out/linux/linux_grab
    CARET_REGION="22 246 396 40"
    mark
    send click 220 266
    sleep 0.3
    send type weather
    if wait_for ' title=Searched weather'; then
        mark
        wait_for '^paint ' 2
        DISPLAY=$DISPLAY_NAME "$GRAB" "$WORK/caret.png" 0 0 1100 800 > /dev/null
        read -r -a caret <<< "$(python3 "$HERE/caret_stats.py" "$WORK/caret.png" $CARET_REGION 14 2> /dev/null)"
    else
        caret=(carets "?" at "-" ink_right -1)
    fi
    if [ "${caret[1]}" = 1 ]; then pass input_caret_one "${caret[*]}"; else fail input_caret_one "want 1 caret in the field, got: ${caret[*]} ($(last_seen)); $WORK/caret.png"; fi
    # The one caret on the text's line: that line (16 x 0.8333 x 1.2 = 16 px) is centered in the 44 px
    # box, so its top is 14 px under the box's (244), give or take 2; its left edge 1..4 px past the ink.
    caret_top=$(echo "${caret[3]:-}" | sed -n 's|^[0-9]*-[0-9]*/\([0-9]*\)-[0-9]*$|\1|p')
    caret_left=$(echo "${caret[3]:-}" | sed -n 's|^\([0-9]*\)-.*|\1|p')
    ink_right=${caret[5]:--1}
    if [ "${caret[1]}" = 1 ] && [ -n "$caret_top" ] && [ "$caret_top" -ge 256 ] && [ "$caret_top" -le 260 ] &&
        [ "$((caret_left - ink_right))" -ge 1 ] && [ "$((caret_left - ink_right))" -le 4 ]; then
        pass input_caret_place "top $caret_top (box 244), left $caret_left after ink at $ink_right"
    else
        fail input_caret_place "want top 256..260 and 1..4 px after the ink: ${caret[*]}; $WORK/caret.png"
    fi
    # A click on the URL field takes the keyboard from the page: the field is blurred (its listener
    # retitles the page) and no caret is left in it beside the URL field's.
    mark
    send click 300 54
    if wait_for ' title=Blurred weather'; then
        mark
        wait_for '^paint ' 2
        DISPLAY=$DISPLAY_NAME "$GRAB" "$WORK/caret-url.png" 0 0 1100 800 > /dev/null
        read -r -a caret <<< "$(python3 "$HERE/caret_stats.py" "$WORK/caret-url.png" $CARET_REGION 14 2> /dev/null)"
        if [ "${caret[1]}" = 0 ]; then pass input_caret_url_blur "blurred, ${caret[*]}"; else fail input_caret_url_blur "blurred but ${caret[*]}; $WORK/caret-url.png"; fi
    else
        DISPLAY=$DISPLAY_NAME "$GRAB" "$WORK/caret-url.png" 0 0 1100 800 > /dev/null
        read -r -a caret <<< "$(python3 "$HERE/caret_stats.py" "$WORK/caret-url.png" $CARET_REGION 14 2> /dev/null)"
        fail input_caret_url_blur "no blur after the URL click ($(last_seen)); field: ${caret[*]}; $WORK/caret-url.png"
    fi
    send key Escape
    mark
    send wheel down 2
    wait_for '^paint .* scroll=0,288$' && wheel_down=1 || wheel_down=0
    mark
    send wheel up 2
    if [ "$wheel_down" = 1 ] && wait_for '^paint .* scroll=0,0$'; then pass input_wheel "2 notches down to 288 px, back to 0"; else fail input_wheel "no scroll=0,288 then 0,0 paint"; fi
    mark
    send click 60 110
    if wait_for ' title=Second page'; then pass input_link "a click on the link navigated"; else fail input_link "no 'Second page' ($(last_seen))"; fi
    mark
    send key Left alt
    if wait_for 'loading=0 .* title=Input page'; then pass input_back "Alt+Left"; else fail input_back "no 'Input page' ($(last_seen))"; fi
    mark
    send key l ctrl
    send type "http://127.0.0.1:$HTTP_PORT/second.html"
    send key Return
    if wait_for ' title=Second page'; then pass input_url "Ctrl+L, typed the address, Enter"; else fail input_url "no 'Second page' ($(last_seen))"; fi
    # Page text selection (#133): Ctrl+A then Ctrl+C on the page, then a double click on a word.
    sleep 0.3
    send key a ctrl
    send key c ctrl
    sleep 0.3
    copied=$(send clipboard-get 2>&1)
    if [ "$copied" = "$(printf 'Second page\nThe other tab of the restore case.')" ]; then pass input_select_all_copy "Ctrl+A, Ctrl+C on the page: '$copied'"; else fail input_select_all_copy "CLIPBOARD gave '$copied'"; fi
    send clicks 30 150 2
    send key c ctrl
    sleep 0.3
    copied=$(send clipboard-get 2>&1)
    if [ "$copied" = "The" ]; then pass input_select_word "a double click on 'The' copied it"; else fail input_select_word "CLIPBOARD gave '$copied'"; fi
    send key l ctrl
    send key c ctrl
    sleep 0.3
    copied=$(send clipboard-get 2>&1)
    if [ "$copied" = "http://127.0.0.1:$HTTP_PORT/second.html" ]; then pass input_copy "another client read CLIPBOARD: $copied"; else fail input_copy "CLIPBOARD gave '$copied'"; fi
    send key Escape
    # Started directly, not through send(): $! must be the owner itself for the kill below.
    DISPLAY=$DISPLAY_NAME "$INPUT" "$WINDOW" clipboard-set "http://127.0.0.1:$HTTP_PORT/index.html" 8 &
    OWNER_PID=$!
    sleep 0.5
    mark
    send key l ctrl
    send key v ctrl
    sleep 0.5
    send key Return
    if wait_for ' title=Linux smoke ok'; then pass input_paste "Ctrl+V took another client's CLIPBOARD, Enter loaded it"; else fail input_paste "no 'Linux smoke ok' ($(last_seen))"; fi
    kill "$OWNER_PID" 2> /dev/null
    mark
    send key t ctrl
    if wait_for '^chrome tabs=2 ' && wait_for '^command url.focus'; then pass input_tab_new "Ctrl+T: a second tab, the URL field asked for"; else fail input_tab_new "no tabs=2 + url.focus"; fi
    send key Escape
    mark
    send key p ctrl shift
    wait_for '^command palette.open' && opened=1 || opened=0
    send type "tab.close"
    send key Return
    if [ "$opened" = 1 ] && wait_for '^chrome tabs=1 '; then pass input_palette "Ctrl+Shift+P, typed tab.close, Enter"; else fail input_palette "palette.open $opened; no tabs=1"; fi
    # Closed the way a window manager closes it (the other runs end with SIGTERM).
    send close
    for _ in $(seq 100); do
        kill -0 "$INPUT_PID" 2> /dev/null || break
        sleep 0.1
    done
    if grep -q '^exit 0$' "$TRACE"; then
        pass input_close "WM_DELETE_WINDOW: $(grep -o '^http stop .*' "$TRACE")"
    else
        fail input_close "no clean exit after WM_DELETE_WINDOW: $(tail -1 "$TRACE")"
        kill -TERM "$INPUT_PID" 2> /dev/null
    fi
fi

finish
