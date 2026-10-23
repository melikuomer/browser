#!/usr/bin/env python3
# A small static server for web-platform-tests (milestone 10), standing in for wptserve.
# Serves the WPT checkout (scripts/wpt-checkout.sh) on loopback and does the three things
# the tests here rely on:
#   - .sub. files get WPT's token substitution ({{host}}, {{ports[http][0]}}, {{GET[x]}},
#     {{location[...]}}, {{uuid()}}); tokens that name other hosts or ports are left as
#     they are, and tests using them are skipped by the runner (tests/wpt/run.py).
#   - foo.any.html / foo.window.html are generated from foo.any.js / foo.window.js with
#     WPT's window wrapper (META: script=..., title, timeout); the dedicated worker variants
#     (#83) as wptserve makes them: foo.any.worker.html runs foo.any.worker.js (generated:
#     importScripts of the harness, the META scripts and foo.any.js, then done()) in a Worker,
#     foo.any.worker-module.html the same as a module worker, and foo.worker.html runs the
#     test's own foo.worker.js.
#   - /resources/testharnessreport.js gets wptrunner's settings (output off, explicit
#     timeout) and a completion callback that leaves the results as JSON in
#     window.__wptResults, which the host runner polls (no window.opener here).
# Python request handlers (*.py) are not run: they answer 404 and the tests that need them
# are counted as skipped by the runner.
#   server.py <wpt root> <port>
import http.server
import os
import re
import socketserver
import sys
import urllib.parse
import uuid

ROOT = os.path.abspath(sys.argv[1])
PORT = int(sys.argv[2])

REPORT_HOOK = b"""
// --- host runner hook (tests/wpt/server.py) ---
// As wptrunner's own testharnessreport.js: no HTML results table in the page, and the
// runner, not the harness, decides when a test has timed out (it calls tests.timeout()).
setup({output: false, explicit_timeout: true});
add_completion_callback(function (tests, status) {
    var list = [];
    for (var i = 0; i < tests.length; i++)
        list.push({name: String(tests[i].name), status: tests[i].status, message: tests[i].message == null ? null : String(tests[i].message)});
    window.__wptResults = JSON.stringify({status: status.status, message: status.message == null ? null : String(status.message), tests: list});
});
"""


def metas(source):
    found = []
    for line in source.splitlines():
        match = re.match(r"\s*//\s*META:\s*(\w+)=(.*)$", line)
        if match:
            found.append((match.group(1), match.group(2).strip()))
        elif line.strip() and not line.strip().startswith("//"):
            break
    return found


def wrapper(js_path, url_path):
    with open(js_path, encoding="utf-8", errors="replace") as handle:
        source = handle.read()
    parts = ["<!doctype html>\n<meta charset=utf-8>\n"]
    title = None
    scripts = []
    timeout_long = False
    for key, value in metas(source):
        if key == "title":
            title = value
        elif key == "script":
            scripts.append(value)
        elif key == "timeout" and value == "long":
            timeout_long = True
    if timeout_long:
        parts.append('<meta name="timeout" content="long">\n')
    if title:
        parts.append("<title>%s</title>\n" % title.replace("<", "&lt;"))
    parts.append("<script>self.GLOBAL = {isWindow: function () { return true; }, isWorker: function () { return false; }, "
                 "isShadowRealm: function () { return false; }};</script>\n")
    parts.append('<script src="/resources/testharness.js"></script>\n<script src="/resources/testharnessreport.js"></script>\n')
    for script in scripts:
        parts.append('<script src="%s"></script>\n' % script)
    parts.append('<div id=log></div>\n<script src="%s"></script>\n' % os.path.basename(js_path))
    return "".join(parts).encode("utf-8")


def worker_page(js_path, worker_url, module):
    """The window half of a worker test: the harness in the page collects the worker's results."""
    with open(js_path, encoding="utf-8", errors="replace") as handle:
        source = handle.read()
    parts = ["<!doctype html>\n<meta charset=utf-8>\n"]
    for key, value in metas(source):
        if key == "title":
            parts.append("<title>%s</title>\n" % value.replace("<", "&lt;"))
        elif key == "timeout" and value == "long":
            parts.append('<meta name="timeout" content="long">\n')
    parts.append('<script src="/resources/testharness.js"></script>\n<script src="/resources/testharnessreport.js"></script>\n')
    options = ', {type: "module"}' if module else ""
    parts.append('<div id=log></div>\n<script>\nfetch_tests_from_worker(new Worker("%s"%s));\n</script>\n' % (worker_url, options))
    return "".join(parts).encode("utf-8")


def worker_script(js_path, url_path, module):
    """foo.any.worker.js / foo.any.worker-module.js: the harness, META scripts and the test, in the worker."""
    with open(js_path, encoding="utf-8", errors="replace") as handle:
        source = handle.read()
    scripts = [value for key, value in metas(source) if key == "script"]
    test = os.path.basename(js_path)
    lines = ["self.GLOBAL = {isWindow: function () { return false; }, isWorker: function () { return true; }, "
             "isShadowRealm: function () { return false; }};"]
    if module:
        lines.append('import "/resources/testharness.js";')
        lines.extend('import "%s";' % script for script in scripts)
        lines.append('import "./%s";' % test)
    else:
        lines.append('importScripts("/resources/testharness.js");')
        lines.extend('importScripts("%s");' % script for script in scripts)
        lines.append('importScripts("%s");' % test)
    lines.append("done();")
    return ("\n".join(lines) + "\n").encode("utf-8")


def substitute(text, query, host_header):
    get = urllib.parse.parse_qs(query)

    def replace(match):
        token = match.group(1).strip()
        if token == "host":
            return "127.0.0.1"
        if token in ("ports[http][0]", "ports[http][0]|"):
            return str(PORT)
        if token == "uuid()":
            return str(uuid.uuid4())
        get_match = re.match(r"GET\[(\w+)\]", token)
        if get_match:
            return get.get(get_match.group(1), [""])[0]
        location_match = re.match(r"location\[(\w+)\]", token)
        if location_match:
            part = location_match.group(1)
            return {"host": "127.0.0.1:%d" % PORT, "hostname": "127.0.0.1", "port": str(PORT), "scheme": "http",
                    "server": "http://127.0.0.1:%d" % PORT}.get(part, match.group(0))
        return match.group(0)

    return re.sub(r"\{\{([^}]*)\}\}", replace, text)


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *arguments, **keywords):
        super().__init__(*arguments, directory=ROOT, **keywords)

    def log_message(self, *arguments):
        pass

    def send_bytes(self, body, content_type, extra=()):
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for name, value in extra:
            self.send_header(name, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        self.rfile.read(length)
        self.do_GET()

    def do_GET(self):
        parsed = urllib.parse.urlsplit(self.path)
        path = urllib.parse.unquote(parsed.path)
        local = os.path.normpath(os.path.join(ROOT, path.lstrip("/")))
        if not local.startswith(ROOT):
            self.send_error(403)
            return
        if path == "/resources/WebIDLParser.js":
            # wptserve's alias for the vendored webidl2 parser (idlharness.js loads it).
            path = "/resources/webidl2/lib/webidl2.js"
            local = os.path.join(ROOT, path.lstrip("/"))
        if path == "/resources/testharnessreport.js":
            with open(local, "rb") as handle:
                self.send_bytes(handle.read() + REPORT_HOOK, "text/javascript; charset=utf-8")
            return
        for suffix, source_suffix in ((".any.html", ".any.js"), (".window.html", ".window.js")):
            if path.endswith(suffix) and not os.path.exists(local):
                js_path = local[: -len(suffix)] + source_suffix
                if os.path.exists(js_path):
                    self.send_bytes(wrapper(js_path, path), "text/html; charset=utf-8")
                    return
        # Worker variants (#83). Order matters: ".any.worker-module.html" also ends in ".html".
        for suffix, source_suffix, kind in ((".any.worker-module.html", ".any.js", "page-module"), (".any.worker.html", ".any.js", "page"),
                                            (".any.worker-module.js", ".any.js", "script-module"), (".any.worker.js", ".any.js", "script"),
                                            (".worker.html", ".worker.js", "own")):
            if not path.endswith(suffix) or os.path.exists(local):
                continue
            js_path = local[: -len(suffix)] + source_suffix
            if not os.path.exists(js_path):
                continue
            name = os.path.basename(path)[: -len(suffix)]
            if kind == "page":
                self.send_bytes(worker_page(js_path, name + ".any.worker.js" + (("?" + parsed.query) if parsed.query else ""), False), "text/html; charset=utf-8")
            elif kind == "page-module":
                self.send_bytes(worker_page(js_path, name + ".any.worker-module.js" + (("?" + parsed.query) if parsed.query else ""), True),
                                "text/html; charset=utf-8")
            elif kind == "own":
                self.send_bytes(worker_page(js_path, name + ".worker.js", False), "text/html; charset=utf-8")
            else:
                self.send_bytes(worker_script(js_path, path, kind == "script-module"), "text/javascript; charset=utf-8")
            return
        if path.endswith(".py"):
            self.send_error(404, "python handlers are not run here")
            return
        if ".sub." in os.path.basename(local) and os.path.isfile(local):
            with open(local, "rb") as handle:
                text = handle.read().decode("utf-8", "surrogateescape")
            body = substitute(text, parsed.query, self.headers.get("Host")).encode("utf-8", "surrogateescape")
            self.send_bytes(body, self.guess_type(local))
            return
        if os.path.isfile(local) and os.path.isfile(local + ".headers"):
            # WPT's per-file header overrides (Content-Type, CSP...).
            extra = []
            content_type = self.guess_type(local)
            with open(local + ".headers", encoding="utf-8", errors="replace") as handle:
                for line in handle:
                    if ":" in line:
                        name, value = line.split(":", 1)
                        if name.strip().lower() == "content-type":
                            content_type = value.strip()
                        else:
                            extra.append((name.strip(), value.strip()))
            with open(local, "rb") as handle:
                self.send_bytes(handle.read(), content_type, extra)
            return
        super().do_GET()

    def guess_type(self, path):
        if path.endswith((".js", ".mjs")):
            return "text/javascript; charset=utf-8"
        if path.endswith((".html", ".htm")):
            return "text/html; charset=utf-8"
        if path.endswith((".xhtml", ".xht")):
            return "application/xhtml+xml"
        return super().guess_type(path)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == "__main__":
    Server(("127.0.0.1", PORT), Handler).serve_forever()
