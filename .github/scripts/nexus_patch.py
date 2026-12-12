"""Upload release/UDE-Patch.zip to the UDE Nexus page as the "UDE Patch" file.

The 2 GB main file is never uploaded from here: Tony uploads that himself. This only sends the small
patch (changed scripts / plugin) since the last main file.

- Finds the mod's unique id from the game-scoped id (skyrimspecialedition/3093).
- Posts the changelog first (Nexus only shows an API changelog after the page rebuilds, which the
  upload triggers).
- Uploads the zip (multipart upload, as Nexus-Mods/upload-action does).
- If an active file named "UDE Patch" exists, adds the zip as a new version of it and archives the
  old one. If not, creates the "UDE Patch" file (Optional files). So no file id has to be filled in.
- Sets the mod's version to the patch version.

Env: NEXUSMODS_API_KEY, VERSION, ZIP, CHANGELOG (lines), DESCRIPTION, FILE_NAME.
Standard library only.
"""
import json
import os
import sys
import time
import urllib.error
import urllib.request

API = "https://api.nexusmods.com/v3"
GAME = "skyrimspecialedition"
GAME_MOD_ID = "3093"
UA = "UDE-patch-release"

KEY = os.environ["NEXUSMODS_API_KEY"]
VERSION = os.environ["VERSION"]
ZIP = os.environ["ZIP"]
CHANGELOG = os.environ.get("CHANGELOG", "").strip()
DESCRIPTION = os.environ.get("DESCRIPTION", "").strip()
FILE_NAME = os.environ.get("FILE_NAME", "UDE Patch").strip()


def call(method, path, body=None, ok=(200, 201)):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(API + path, data=data, method=method,
                                 headers={"apikey": KEY, "User-Agent": UA,
                                          "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            code, text = r.status, r.read().decode()
    except urllib.error.HTTPError as e:
        code, text = e.code, e.read().decode(errors="replace")
    if code not in ok:
        print(f"::error::{method} {path} -> HTTP {code}: {text[:500]}")
        sys.exit(1)
    return json.loads(text) if text else {}


def raw(method, url, data, headers):
    req = urllib.request.Request(url, data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=600) as r:
            return r.status, r.headers, r.read()
    except urllib.error.HTTPError as e:
        print(f"::error::{method} upload step -> HTTP {e.code}: {e.read()[:500]!r}")
        sys.exit(1)


# 1. The mod's unique id
mod = call("GET", f"/games/{GAME}/mods/{GAME_MOD_ID}")["data"]
mod_id = mod["id"]
print(f"Mod {mod.get('name')} unique id {mod_id}, current version {mod.get('version')}")

# 2. Existing "UDE Patch" file?
files = call("GET", f"/mods/{mod_id}/files")["data"]["mod_files"]
existing = [f for f in files if f["name"].strip().lower() == FILE_NAME.lower() and f.get("is_active")]
file_id = existing[0]["id"] if existing else None
print(f"Existing '{FILE_NAME}' file: {file_id or 'none - will create it'}")

# 3. Changelog first
if CHANGELOG:
    call("POST", f"/mods/{mod_id}/changelogs", {"version": VERSION, "changelog": CHANGELOG})
    print("Changelog posted")

# 4. Upload the zip
size = os.path.getsize(ZIP)
up = call("POST", "/uploads/multipart", {"filename": os.path.basename(ZIP), "size_bytes": str(size)})["data"]
upload_id, urls, part_size = up["id"], up["part_presigned_urls"], int(up["part_size_bytes"])
parts = []
with open(ZIP, "rb") as f:
    for n, url in enumerate(urls, 1):
        chunk = f.read(part_size)
        _, headers, _ = raw("PUT", url, chunk, {"Content-Type": "application/octet-stream",
                                                 "Content-Length": str(len(chunk))})
        etag = (headers.get("ETag") or "").replace('"', "")
        if not etag:
            print(f"::error::no ETag for part {n}")
            sys.exit(1)
        parts.append((n, etag))
xml = "<CompleteMultipartUpload>\n" + "\n".join(
    f"  <Part>\n    <PartNumber>{n}</PartNumber>\n    <ETag>{e}</ETag>\n  </Part>" for n, e in parts
) + "\n</CompleteMultipartUpload>"
raw("POST", up["complete_presigned_url"], xml.encode(), {"Content-Type": "application/xml"})
call("POST", f"/uploads/{upload_id}/finalise")
for _ in range(120):
    if call("GET", f"/uploads/{upload_id}")["data"]["state"] == "available":
        break
    time.sleep(5)
else:
    print("::error::upload never became available")
    sys.exit(1)
print(f"Uploaded {ZIP} ({size} bytes)")

# 5. New version of the patch file, or the first one
common = {
    "upload_id": upload_id,
    "name": FILE_NAME,
    "description": DESCRIPTION or None,
    "version": VERSION,
    "file_category": "optional",
    "allow_mod_manager_download": True,
    "show_requirements_pop_up": False,
    "update_mod_version": True,
}
if file_id:
    call("POST", f"/mod-files/{file_id}/versions", dict(common, archive_existing_file=True))
    print(f"Added version {VERSION} to '{FILE_NAME}' (old version archived)")
else:
    call("POST", "/mod-files", dict(common, mod_id=mod_id, primary_mod_manager_download=False))
    print(f"Created '{FILE_NAME}' version {VERSION}")
