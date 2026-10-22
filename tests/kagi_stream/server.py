#!/usr/bin/env python3
# A local stand-in for kagi.com's search stream (#75): the page loads Kagi's own public
# k_serp.js (tests/fixtures/sites/kagi-k_serp-8de782a.js, saved 2026-10-22) and calls its
# fetchStream() against /socket, which answers the way Kagi's "fetch_stream" setting is
# answered: Content-Type application/vnd.kagi.stream, chunked, "tag:data\0\n" messages that
# arrive over time and are cut at awkward places (inside a message, inside a UTF-8 character).
# /socket-forever sends one message and then nothing until the client goes away (the abort
# path: Kagi aborts the previous search's stream when a new search starts).
#   tests/kagi_stream/server.py <port file>   (binds 127.0.0.1 on a free port, writes it there)
import http.server
import os
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, 'fixtures', 'sites', 'kagi-k_serp-8de782a.js')
PIECE_GAP_SECONDS = 0.25
PIECES = [
    b'search:{"q":"browser"}\x00\n' + b'top:<div class="res">First caf',
    b'\xc3',
    b'\xa9 result</div>\x00\nnav:',
    b'page 2\x00\n',
    b'done:\xe2\x9c\x93\x00\n',
]
PAGE = b'''<!doctype html>
<html><head><meta charset="utf-8"><title>Kagi fetchStream</title></head>
<body>
<div id="results"></div>
<script src="/asset/8de782a/js/k_serp.js"></script>
<script>
window.__kagi = { events: [], finished: false, aborted: null, error: null, done: false };
var started = performance.now();
function record(event) {
    var entry = { at: Math.round(performance.now() - started) };
    for (var key in event)
        entry[key] = event[key];
    window.__kagi.events.push(entry);
}
fetchStream('/socket?q=browser', {}, record).then(function () {
    window.__kagi.finished = true;
    var controller = new AbortController();
    return fetchStream('/socket-forever?q=next', { signal: controller.signal }, function (event) {
        if (event.message)
            controller.abort();
    }).then(function () {
        window.__kagi.aborted = 'resolved';
    }, function (error) {
        window.__kagi.aborted = error && error.name;
    });
}, function (error) {
    window.__kagi.error = String(error);
}).then(function () {
    window.__kagi.done = true;
});
</script>
</body></html>
'''


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, format, *arguments):
        sys.stderr.write('server: ' + (format % arguments) + '\n')

    def whole(self, status, content_type, body):
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Connection', 'close')
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def chunk(self, piece):
        self.wfile.write(b'%x\r\n' % len(piece) + piece + b'\r\n')
        self.wfile.flush()

    def stream_head(self):
        self.send_response(200)
        self.send_header('Content-Type', 'application/vnd.kagi.stream')
        self.send_header('Transfer-Encoding', 'chunked')
        self.send_header('Cache-Control', 'no-cache')
        self.end_headers()
        self.wfile.flush()

    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/search':
            self.whole(200, 'text/html; charset=utf-8', PAGE)
        elif path == '/asset/8de782a/js/k_serp.js':
            with open(SCRIPT, 'rb') as script:
                self.whole(200, 'application/javascript', script.read())
        elif path == '/socket':
            accept = self.headers.get('Accept', '')
            sys.stderr.write('server: /socket Accept: %s\n' % accept)
            self.stream_head()
            for piece in PIECES:
                time.sleep(PIECE_GAP_SECONDS)
                self.chunk(piece)
            time.sleep(PIECE_GAP_SECONDS)
            self.wfile.write(b'0\r\n\r\n')
            self.wfile.flush()
            self.close_connection = True
        elif path == '/socket-forever':
            self.stream_head()
            self.chunk(b'search:{"q":"next"}\x00\n')
            # Then nothing: the page aborts. Held for 10 s at most, then the stream ends.
            time.sleep(10)
            try:
                self.wfile.write(b'0\r\n\r\n')
            except (BrokenPipeError, ConnectionResetError):
                pass
            self.close_connection = True
        else:
            self.whole(404, 'text/plain', b'not here')


def main():
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    server.daemon_threads = True
    with open(sys.argv[1], 'w') as port_file:
        port_file.write(str(server.server_address[1]))
    server.serve_forever()


if __name__ == '__main__':
    main()
