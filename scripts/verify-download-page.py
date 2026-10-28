#!/usr/bin/env python3
# Checks a download page before it is published: prints the page text (payload stripped), confirms the
# download script makes no network calls, and decodes the embedded zip to print each member's size and
# SHA-256 so it can be compared with the hash the page claims. Releases are named by the 12-char commit
# they were built from (owner, 2026-10-28), which says nothing about the bytes: the member's sha256 is
# what gets checked (against the argument, and it must be the one the page shows beside the commit).
# The member must be named browser-<commit12>[-variant].apk/.exe/-linux, the page must show that commit,
# and the save filename must be the member's name as a zip (browser-<commit12>-apk.zip and so on).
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
filenames = re.findall(r'filename: \"([^\"]+)\"', tail)
print(f"\ncss/head chars {main_start} | script chars {len(tail)} | filename {filenames} | network calls {network}")
archive = zipfile.ZipFile(io.BytesIO(base64.b64decode(payload.group(2).strip())))
ok = not network
for name in archive.namelist():
    data = archive.read(name)
    digest = hashlib.sha256(data).hexdigest()
    print(f"zip member {name} {len(data)} B sha256 {digest}")
    name_match = re.fullmatch(r"browser-([0-9a-f]{12})((-[a-z][a-z-]*)?\.apk|\.exe|-linux)", name)
    if not name_match:
        ok = False
        print(f"NAME MISMATCH: {name} is not browser-<commit12>[-variant].apk/.exe/-linux")
    elif f"commit {name_match.group(1)}" not in text:
        ok = False
        print(f"COMMIT NOT SHOWN: the page text has no 'commit {name_match.group(1)}'")
    if digest not in text:
        ok = False
        print("SHA256 NOT SHOWN: the page text does not carry the member's sha256")
    zip_name = name.replace(".", "-") + ".zip"
    if filenames != [zip_name]:
        ok = False
        print(f"FILENAME MISMATCH: the page saves {filenames}, expected ['{zip_name}']")
    if expected and digest != expected:
        ok = False
        print(f"MISMATCH: expected {expected}")
print("OK" if ok else "NOT OK")
sys.exit(0 if ok else 1)
