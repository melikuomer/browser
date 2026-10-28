#!/usr/bin/env python3
"""Render the APK download page from download-page/template.html.

   download-page.py <out/browser-<commit12>.apk> <notes.html> [template.html] [index.html]
   download-page.py out/browser-<commit12>.exe <notes.html> template-windows.html index-windows.html

Release files are named by the 12-char commit they were built from (owner, 2026-10-28), and that
name is the page's label. The commit does not pin the bytes, so the page shows the file's sha256
beside it, computed here from the file itself. A file whose name is not browser-<commit12> for a
commit in this repo is refused: the label would point at code that does not exist.

The page is published as a claude.ai artifact. Artifacts can't serve an .apk, so the
APK goes inside a zip embedded as base64, and the page saves it through the artifact
`downloads` capability. Rendering from a template (not patching the last page) means
a bad run can't corrupt the next one. Fails over the 16 MB artifact limit.
"""
import base64
import hashlib
import io
import os
import re
import subprocess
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
apk_name = os.path.basename(apk_path)
# A measurement variant (scripts/build.sh --variant) is browser-<commit12>-<variant>.apk.
name_match = re.fullmatch(r"browser-([0-9a-f]{12})((-[a-z][a-z-]*)?\.apk|\.exe|-linux)", apk_name)
if not name_match:
    sys.exit(f"{apk_path}: a release is named browser-<commit12>[-variant].apk/.exe/-linux")
label = name_match.group(1)
commit_check = subprocess.run(["git", "-C", here, "cat-file", "-e", f"{label}^{{commit}}"], capture_output=True)
if commit_check.returncode != 0:
    sys.exit(f"{apk_path}: {label} is not a commit in this repo")
# The APK and the exe of one release share the commit, so the zip keeps the extension in its name
# (browser-<commit12>-apk.zip, -exe.zip): saving both into one Downloads folder must not collide.
zip_name = apk_name.replace(".", "-") + ".zip"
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
