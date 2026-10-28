#!/usr/bin/env python3
"""Render the APK download page from download-page/template.html.

   download-page.py <out/browser-<hash12>.apk> <notes.html> [template.html] [index.html]
   download-page.py out/browser-<hash12>.exe <notes.html> template-windows.html index-windows.html

Builds are named by the first 12 hex digits of their sha256 (owner, 2026-10-28), and that is
the page's label and the in-page file name too. The name is re-derived from the bytes here and
a file whose name disagrees is refused: a renamed or stale copy would put one build's label on
another build's bytes.

The page is published as a claude.ai artifact. Artifacts can't serve an .apk, so the
APK goes inside a zip embedded as base64, and the page saves it through the artifact
`downloads` capability. Rendering from a template (not patching the last page) means
a bad run can't corrupt the next one. Fails over the 16 MB artifact limit.
"""
import base64
import hashlib
import io
import os
import sys
import zipfile

apk_path = sys.argv[1]
notes_html = open(sys.argv[2]).read()
here = os.path.dirname(os.path.abspath(__file__))
page_directory = os.path.join(here, "..", "download-page")
# Optional template and output name: the Windows exe gets its own page
# (template-windows.html -> index-windows.html) so the APK page stays as it is.
template_name = sys.argv[3] if len(sys.argv) > 3 else "template.html"
output_name = sys.argv[4] if len(sys.argv) > 4 else "index.html"

apk_bytes = open(apk_path, "rb").read()
sha256 = hashlib.sha256(apk_bytes).hexdigest()
label = sha256[:12]
apk_name = os.path.basename(apk_path)
if apk_name not in (f"browser-{label}.apk", f"browser-{label}.exe", f"browser-{label}-linux"):
    sys.exit(f"{apk_path}: its sha256 starts {label}, so it should be named browser-{label}.apk/.exe/-linux")
zip_name = f"browser-{label}.zip"
zip_buffer = io.BytesIO()
with zipfile.ZipFile(zip_buffer, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
    archive.writestr(apk_name, apk_bytes)
payload = base64.b64encode(zip_buffer.getvalue()).decode()

page = open(os.path.join(page_directory, template_name)).read()
replacements = {
    "{{LABEL}}": label,
    "{{SIZE_MB}}": f"{len(apk_bytes) / 1048576:.1f}",
    "{{APK_NAME}}": apk_name,
    "{{ZIP_NAME}}": zip_name,
    "{{NOTES_HTML}}": notes_html,
    "{{SHA256}}": sha256,
    "{{PAYLOAD}}": payload,
}
for placeholder, value in replacements.items():
    page = page.replace(placeholder, value)
if "{{" in page:
    sys.exit("unfilled placeholder left in the page")
size = len(page.encode())
if size > 16 * 1024 * 1024:
    sys.exit(f"page would be {size} bytes, over the 16 MB limit")
output_path = os.path.join(page_directory, output_name)
open(output_path, "w").write(page)
print(f"{output_path}: {label}, apk {len(apk_bytes)} B, page {size} B, sha256 {sha256}")
