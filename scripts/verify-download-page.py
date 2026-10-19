#!/usr/bin/env python3
# Checks a download page before it is published: prints the page text (payload stripped), confirms the
# download script makes no network calls, and decodes the embedded zip to print each member's size and
# SHA-256 so it can be compared with the hash the page claims.
#   verify-download-page.py [download-page/index.html] [expected-sha256]
import base64
import hashlib
import io
import re
import sys
import zipfile

path = sys.argv[1] if len(sys.argv) > 1 else "download-page/index.html"
expected = sys.argv[2].lower() if len(sys.argv) > 2 else None
page = open(path, encoding="utf-8").read()
payload = re.search(r'(<script[^>]*id="payload"[^>]*>)(.*?)(</script>)', page, re.S)
if not payload:
    sys.exit("no <script id=\"payload\"> found")
rest = page.replace(payload.group(2), "…")
main_start = rest.index("<main>")
script_start = rest.index('<script type="application/octet-stream"')
text = re.sub(r"\s+", " ", re.sub(r"<[^>]+>", " ", rest[main_start:script_start]))
print(text.strip()[:2000])
tail = rest[script_start:]
network = bool(re.search(r"fetch\(|XMLHttpRequest|import\(|src=", tail))
print(f"\ncss/head chars {main_start} | script chars {len(tail)} | filename {re.findall(r'filename: \"([^\"]+)\"', tail)} | network calls {network}")
archive = zipfile.ZipFile(io.BytesIO(base64.b64decode(payload.group(2).strip())))
ok = not network
for name in archive.namelist():
    data = archive.read(name)
    digest = hashlib.sha256(data).hexdigest()
    print(f"zip member {name} {len(data)} B sha256 {digest}")
    if expected and digest != expected:
        ok = False
        print(f"MISMATCH: expected {expected}")
print("OK" if ok else "NOT OK")
sys.exit(0 if ok else 1)
