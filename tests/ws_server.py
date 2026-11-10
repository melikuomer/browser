#!/usr/bin/env python3
"""A WebSocket test server for #193: RFC 6455, stdlib only, one thread per connection.

    ws_server.py PORT_FILE [--tls CERT KEY] [--port N]

It binds 127.0.0.1 (port 0 unless --port), writes the chosen port to PORT_FILE once it
listens, and serves two kinds of request on the same port:

  GET <path> without Upgrade   a page from PAGES (below), or /cookie-set, /log
  GET <path> with Upgrade      a WebSocket; the path picks the behaviour

The path is the whole script of a test, so a test names what it wants in its URL:

  /echo            echoes every text and binary message back, same type
  /sub?a,b,c       selects the first protocol the client offered that is in the list
  /sub-bad         answers with a protocol the client did not offer
  /close?code=4001&reason=bye   sends the message "hello", then closes with that code
  /close-first     closes with 1000 as soon as the connection is open
  /ping            sends a ping, then "ping-seen" or "no-pong" depending on the pong
  /fragmented      sends "frag-ment-ed" as text in three fragments with a ping in between
  /fragmented-bin  the same as binary: bytes 0..8 in three fragments
  /oversize        sends a binary message of 70 MB (over the client's 64 MB cap)
  /bad-utf8        sends a text frame with invalid UTF-8
  /masked          sends a masked frame (a server must not)
  /reserved        sends a frame with RSV1 set
  /cookie          the upgrade answers Set-Cookie: wscookie=1; "cookie" request header is echoed as the first message
  /headers         first message: the client's Origin, then User-Agent, as "origin|ua|cookie"
  /bad-accept      the upgrade carries a wrong Sec-WebSocket-Accept
  /no-upgrade      answers 200 and a body instead of 101
  /redirect        answers 302 (a WebSocket handshake must not follow it)
  /ext             answers with Sec-WebSocket-Extensions the client never offered
  /silent          accepts, logs a Close it receives, never answers it (the client must give up)
  /drop            accepts, then closes the TCP connection without a close frame
  /log             (plain GET) the server's event log, one line per event, as text
  /report?TEXT     (plain GET) a page reporting a result: logged as "report TEXT"

Every connection appends lines such as "echo open", "echo close 1000 bye" and
"echo eof" to the log, which is how a test sees that the server noticed a
navigation closing the socket.
"""
import base64
import hashlib
import os
import socket
import ssl
import struct
import sys
import threading
import time
import urllib.parse

GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
LOG = []
LOCK = threading.Lock()

PAGES = {
    "/blank": ("text/html", b"<!doctype html><title>blank</title><body>blank"),
}


def log(line):
    with LOCK:
        LOG.append(line)


def read_exact(connection, count):
    data = b""
    while len(data) < count:
        chunk = connection.recv(count - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data


def read_head(connection):
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = connection.recv(4096)
        if not chunk:
            raise EOFError
        data += chunk
        if len(data) > 65536:
            raise EOFError
    head, _, rest = data.partition(b"\r\n\r\n")
    lines = head.decode("latin-1").split("\r\n")
    headers = {}
    for line in lines[1:]:
        name, _, value = line.partition(":")
        headers[name.strip().lower()] = value.strip()
    return lines[0], headers, rest


def frame(opcode, payload, fin=True, rsv=0, masked=False):
    first = (0x80 if fin else 0) | (rsv << 4) | opcode
    length = len(payload)
    mask_bit = 0x80 if masked else 0
    if length < 126:
        head = struct.pack("!BB", first, mask_bit | length)
    elif length < 65536:
        head = struct.pack("!BBH", first, mask_bit | 126, length)
    else:
        head = struct.pack("!BBQ", first, mask_bit | 127, length)
    if masked:
        key = b"\x01\x02\x03\x04"
        payload = bytes(byte ^ key[index % 4] for index, byte in enumerate(payload))
        return head + key + payload
    return head + payload


def read_frame(connection):
    first, second = read_exact(connection, 2)
    fin = bool(first & 0x80)
    opcode = first & 0x0F
    length = second & 0x7F
    if length == 126:
        length = struct.unpack("!H", read_exact(connection, 2))[0]
    elif length == 127:
        length = struct.unpack("!Q", read_exact(connection, 8))[0]
    key = read_exact(connection, 4) if second & 0x80 else None
    payload = read_exact(connection, length)
    if key:
        payload = bytes(byte ^ key[index % 4] for index, byte in enumerate(payload))
    return fin, opcode, payload, bool(key)


def close_payload(code, reason=""):
    return struct.pack("!H", code) + reason.encode()


def handshake(connection, headers, path, query):
    key = headers.get("sec-websocket-key", "")
    accept = base64.b64encode(hashlib.sha1(key.encode() + GUID).digest()).decode()
    offered = [item.strip() for item in headers.get("sec-websocket-protocol", "").split(",") if item.strip()]
    lines = ["HTTP/1.1 101 Switching Protocols", "Upgrade: websocket", "Connection: Upgrade"]
    if path == "/bad-accept":
        accept = base64.b64encode(hashlib.sha1(b"wrong").digest()).decode()
    lines.append("Sec-WebSocket-Accept: " + accept)
    if path == "/sub":
        wanted = query.split(",")
        for protocol in offered:
            if protocol in wanted:
                lines.append("Sec-WebSocket-Protocol: " + protocol)
                break
    elif path == "/sub-bad":
        lines.append("Sec-WebSocket-Protocol: not-offered")
    elif path == "/ext":
        lines.append("Sec-WebSocket-Extensions: permessage-deflate")
    elif path == "/cookie":
        lines.append("Set-Cookie: wscookie=1; Path=/")
    connection.sendall(("\r\n".join(lines) + "\r\n\r\n").encode("latin-1"))


def serve_socket(connection, headers, path, query):
    name = path.strip("/") or "root"
    log(name + " open")
    if path == "/close-first":
        connection.sendall(frame(8, close_payload(1000, "first")))
    elif path == "/close":
        params = urllib.parse.parse_qs(query)
        connection.sendall(frame(1, b"hello"))
        connection.sendall(frame(8, close_payload(int(params.get("code", ["1000"])[0]), params.get("reason", [""])[0])))
    elif path == "/ping":
        connection.sendall(frame(9, b"are-you-there"))
    elif path == "/fragmented":
        connection.sendall(frame(1, b"frag-", fin=False))
        connection.sendall(frame(9, b"mid"))
        connection.sendall(frame(0, b"ment-", fin=False))
        connection.sendall(frame(0, b"ed"))
    elif path == "/fragmented-bin":
        connection.sendall(frame(2, bytes([0, 1, 2]), fin=False))
        connection.sendall(frame(0, bytes([3, 4, 5]), fin=False))
        connection.sendall(frame(0, bytes([6, 7, 8])))
    elif path == "/oversize":
        connection.sendall(frame(2, b"\0" * (70 * 1024 * 1024)))
    elif path == "/bad-utf8":
        connection.sendall(frame(1, b"ok\xff\xfe"))
    elif path == "/masked":
        connection.sendall(frame(1, b"masked", masked=True))
    elif path == "/reserved":
        connection.sendall(frame(1, b"rsv", rsv=4))
    elif path == "/headers" or path == "/cookie":
        text = headers.get("origin", "-") + "|" + headers.get("user-agent", "-") + "|" + headers.get("cookie", "-")
        connection.sendall(frame(1, text.encode()))
    elif path == "/drop":
        connection.close()
        log(name + " dropped")
        return
    while True:
        try:
            fin, opcode, payload, masked = read_frame(connection)
        except (EOFError, ConnectionError, OSError):
            log(name + " eof")
            return
        if not masked:
            log(name + " unmasked-from-client")
        if opcode == 8:
            code = struct.unpack("!H", payload[:2])[0] if len(payload) >= 2 else 1005
            reason = payload[2:].decode("utf-8", "replace")
            log("%s close %d %s" % (name, code, reason))
            if path == "/silent":
                continue  # sees the Close, never answers it: the client must give up by itself
            try:
                connection.sendall(frame(8, payload))
            except OSError:
                pass
            return
        if opcode == 10:
            if path == "/ping":
                connection.sendall(frame(1, b"ping-seen"))
            continue
        if opcode == 9:
            connection.sendall(frame(10, payload))
            continue
        if path == "/echo":
            connection.sendall(frame(opcode if opcode in (1, 2) else 2, payload))
            log("%s message %d bytes" % (name, len(payload)))
        else:
            log("%s message %d bytes" % (name, len(payload)))


def handle(connection):
    try:
        request, headers, rest = read_head(connection)
        method, target, _ = request.split(" ", 2)
        parsed = urllib.parse.urlsplit(target)
        path = parsed.path
        if headers.get("upgrade", "").lower() == "websocket":
            if path == "/no-upgrade":
                connection.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nno")
                return
            if path == "/redirect":
                connection.sendall(b"HTTP/1.1 302 Found\r\nLocation: /echo\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                return
            handshake(connection, headers, path, parsed.query)
            serve_socket(connection, headers, path, parsed.query)
            return
        if path != "/log":
            log("http " + path)
        if path == "/log":
            with LOCK:
                body = ("\n".join(LOG) + "\n").encode()
            kind = "text/plain"
        elif path == "/report":
            log("report " + urllib.parse.unquote(parsed.query))
            body = b"ok"
            kind = "text/plain"
        elif path == "/cookie-set":
            body = b"set"
            kind = "text/plain"
        elif path in PAGES:
            kind, body = PAGES[path]
        elif os.path.exists(os.path.join(PAGE_ROOT, path.lstrip("/"))) and path != "/":
            with open(os.path.join(PAGE_ROOT, path.lstrip("/")), "rb") as handle_:
                body = handle_.read()
            kind = "text/html"
        else:
            connection.sendall(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            return
        extra = "Set-Cookie: pagecookie=1; Path=/\r\n" if path == "/cookie-set" else ""
        connection.sendall(("HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %d\r\n%sConnection: close\r\n\r\n" % (kind, len(body), extra)).encode() + body)
    except (EOFError, ConnectionError, OSError, ssl.SSLError):
        pass
    finally:
        try:
            connection.close()
        except OSError:
            pass


PAGE_ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures", "websocket")


def main():
    arguments = sys.argv[1:]
    port_file = arguments[0]
    context = None
    port = 0
    index = 1
    while index < len(arguments):
        if arguments[index] == "--tls":
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(arguments[index + 1], arguments[index + 2])
            index += 3
        elif arguments[index] == "--port":
            port = int(arguments[index + 1])
            index += 2
        else:
            index += 1
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", port))
    listener.listen(64)
    with open(port_file + ".tmp", "w") as handle_:
        handle_.write(str(listener.getsockname()[1]))
    os.rename(port_file + ".tmp", port_file)
    while True:
        connection, _ = listener.accept()
        if context:
            try:
                connection = context.wrap_socket(connection, server_side=True)
            except (ssl.SSLError, OSError):
                continue
        threading.Thread(target=handle, args=(connection,), daemon=True).start()


if __name__ == "__main__":
    main()
