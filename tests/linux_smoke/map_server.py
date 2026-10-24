#!/usr/bin/env python3
"""Serves a fixture map (tests/fixtures/loads/*.map: URL<TAB>file) over plain HTTP on 127.0.0.1,
so the Linux skin, which has no fixture mode, can load a saved site (#94: the Russian Wikipedia
screenshots). A request matches an entry by path and query, whatever host the map names; the
page is then opened as http://127.0.0.1:PORT/<the entry's path>. Everything else is a 404, so a
run never reaches the live site.
  map_server.py MAP FIXTURES_DIRECTORY PORT"""
import os
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

map_path, fixtures, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
routes = {}
for line in open(map_path, encoding='utf-8'):
    if '\t' not in line:
        continue
    url, file = line.rstrip('\n').split('\t', 1)
    parts = urlsplit(url)
    routes[parts.path + ('?' + parts.query if parts.query else '')] = os.path.join(fixtures, file)
TYPES = {'.html': 'text/html; charset=utf-8', '.css': 'text/css; charset=utf-8', '.js': 'text/javascript'}


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, format, *arguments):
        pass

    def do_GET(self):
        path = routes.get(self.path)
        if not path:
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        body = open(path, 'rb').read()
        self.send_response(200)
        self.send_header('Content-Type', TYPES.get(os.path.splitext(path)[1], 'application/octet-stream'))
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


ThreadingHTTPServer(('127.0.0.1', port), Handler).serve_forever()
