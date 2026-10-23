#!/usr/bin/env python3
"""Render the APK download page from download-page/template.html.

   download-page.py <apk> <label> <notes.html>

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
label = sys.argv[2]
notes_html = open(sys.argv[3]).read()
here = os.path.dirname(os.path.abspath(__file__))
page_directory = os.path.join(here, "..", "download-page")
# Optional template and output name: the Windows exe gets its own page
# (template-windows.html -> index-windows.html) so the APK page stays as it is.
template_name = sys.argv[4] if len(sys.argv) > 4 else "template.html"
output_name = sys.argv[5] if len(sys.argv) > 5 else "index.html"

apk_bytes = open(apk_path, "rb").read()
apk_name = f"browser-{label}{os.path.splitext(apk_path)[1]}"
zip_name = f"browser-{label}.zip"
sha256 = hashlib.sha256(apk_bytes).hexdigest()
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
