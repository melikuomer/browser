#!/usr/bin/env python3
"""The Linux skin's smoke server (#90): plain HTTP and HTTPS on 127.0.0.1, serving
tests/linux_smoke/site and tests/fixtures/media, shaped to exercise the skin's HTTP client:

- every text answer is gzip'd when the request accepts it;
- style.css and app.js come chunked (with a chunk extension and a trailer, which a client must
  skip), the rest with Content-Length;
- stream.txt is a chunked, gzip'd body sent in three pieces 100 ms apart, each piece flushed
  through the compressor (a streaming client must inflate piece by piece);
- HTTP/1.1 keep-alive: a connection serves requests until the client closes it.

It counts connections and requests (per scheme) and writes them to STATE/stats.json after
every request, and each request to STATE/requests.log, so the test can check that the client
reused connections and asked for gzip.

  server.py SITE MEDIA STATE [CERT KEY]     ports go to STATE/ports ("http https"; https 0
                                            when no certificate is given)
"""
import gzip
import json
import os
import socket
import ssl
import sys
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SITE, MEDIA, STATE = sys.argv[1], sys.argv[2], sys.argv[3]
CERT, KEY = (sys.argv[4], sys.argv[5]) if len(sys.argv) > 5 else (None, None)
CHUNKED = {'/style.css', '/app.js'}
TYPES = {'.webp': 'image/webp', '.html': 'text/html; charset=utf-8', '.css': 'text/css', '.js': 'text/javascript', '.png': 'image/png', '.txt': 'text/plain',
         '.mp4': 'video/mp4', '.webm': 'video/webm', '.mp3': 'audio/mpeg'}
lock = threading.Lock()
stats = {'http': {'connections': 0, 'requests': 0, 'gzip': 0, 'chunked': 0}, 'https': {'connections': 0, 'requests': 0, 'gzip': 0, 'chunked': 0}}


def save():
    temporary = os.path.join(STATE, 'stats.json.tmp')
    with open(temporary, 'w') as file:
        json.dump(stats, file)
    os.replace(temporary, os.path.join(STATE, 'stats.json'))


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    scheme = 'http'

    def setup(self):
        super().setup()
        with lock:
            stats[self.scheme]['connections'] += 1
            save()

    def log_message(self, format, *arguments):
        with open(os.path.join(STATE, 'requests.log'), 'a') as file:
            file.write('%s %s\n' % (self.scheme, format % arguments))

    def count(self, gzipped, chunked):
        with lock:
            stats[self.scheme]['requests'] += 1
            stats[self.scheme]['gzip'] += 1 if gzipped else 0
            stats[self.scheme]['chunked'] += 1 if chunked else 0
            save()

    def do_GET(self):
        path = self.path.split('?')[0]
        accepts_gzip = 'gzip' in self.headers.get('Accept-Encoding', '')
        if path == '/stream.txt':
            self.stream(accepts_gzip)
            return
        if path == '/redirect':
            # Redirects are the core's policy: the platform hands this answer over as it is.
            self.count(False, False)
            self.send_response(302)
            self.send_header('Location', '/second.html')
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if path.startswith('/media/'):
            file_path = os.path.join(MEDIA, os.path.basename(path))
        else:
            file_path = os.path.join(SITE, os.path.basename(path) or 'index.html')
        if not os.path.isfile(file_path):
            self.count(False, False)
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        data = open(file_path, 'rb').read()
        kind = TYPES.get(os.path.splitext(file_path)[1], 'application/octet-stream')
        gzipped = accepts_gzip and (kind.startswith('text/'))
        if gzipped:
            data = gzip.compress(data)
        chunked = path in CHUNKED
        self.count(gzipped, chunked)
        self.send_response(200)
        self.send_header('Content-Type', kind)
        if gzipped:
            self.send_header('Content-Encoding', 'gzip')
        if chunked:
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            for start in range(0, len(data), 700):
                piece = data[start:start + 700]
                extension = ';piece=%d' % start if start == 0 else ''
                self.wfile.write(b'%x%s\r\n%s\r\n' % (len(piece), extension.encode(), piece))
            self.wfile.write(b'0\r\nX-Trailer: yes\r\n\r\n')
        else:
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    def stream(self, accepts_gzip):
        self.count(accepts_gzip, True)
        self.send_response(200)
        self.send_header('Content-Type', 'text/plain')
        self.send_header('Transfer-Encoding', 'chunked')
        if accepts_gzip:
            self.send_header('Content-Encoding', 'gzip')
        self.end_headers()
        compressor = zlib.compressobj(6, zlib.DEFLATED, 31)
        for index in range(3):
            text = (('piece %d ' % index) * 125)[:1000].encode()
            piece = compressor.compress(text) + compressor.flush(zlib.Z_SYNC_FLUSH) if accepts_gzip else text
            self.wfile.write(b'%x\r\n%s\r\n' % (len(piece), piece))
            self.wfile.flush()
            time.sleep(0.1)
        if accepts_gzip:
            tail = compressor.flush()
            self.wfile.write(b'%x\r\n%s\r\n' % (len(tail), tail))
        self.wfile.write(b'0\r\n\r\n')


class SecureHandler(Handler):
    scheme = 'https'


def serve(server):
    server.serve_forever()


plain = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
plain.daemon_threads = True
servers = [plain]
https_port = 0
if CERT:
    secure = ThreadingHTTPServer(('127.0.0.1', 0), SecureHandler)
    secure.daemon_threads = True
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(CERT, KEY)
    # The handshake happens in the handler's thread on its first read, not in accept().
    secure.socket = context.wrap_socket(secure.socket, server_side=True, do_handshake_on_connect=False)
    servers.append(secure)
    https_port = secure.server_address[1]
save()
with open(os.path.join(STATE, 'ports.tmp'), 'w') as file:
    file.write('%d %d\n' % (plain.server_address[1], https_port))
os.replace(os.path.join(STATE, 'ports.tmp'), os.path.join(STATE, 'ports'))
threads = [threading.Thread(target=serve, args=(server,), daemon=True) for server in servers]
for thread in threads:
    thread.start()
try:
    while True:
        time.sleep(3600)
except KeyboardInterrupt:
    pass
