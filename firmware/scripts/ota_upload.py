# PlatformIO pre-script for the `ota` environment: takes the OTA password (and optionally
# the device's address) from include/secrets.h, so they live in one git-ignored place and
# the device and the uploader can't disagree. See DESIGN.md section 5.10.
import os
import re

Import("env")  # noqa: F821 (provided by PlatformIO/SCons)


def read_define(text, name):
    m = re.search(r'^\s*#define\s+%s\s+"((?:[^"\\]|\\.)*)"' % name, text, re.MULTILINE)
    if not m:
        return None
    return re.sub(r"\\(.)", r"\1", m.group(1))  # undo C escapes like \" and \\


secrets_path = os.path.join(env.subst("$PROJECT_DIR"), "include", "secrets.h")  # noqa: F821
try:
    with open(secrets_path, encoding="utf-8") as f:
        secrets = f.read()
except OSError:
    secrets = ""

password = read_define(secrets, "OTA_PASSWORD")
if password:
    env.Append(UPLOAD_FLAGS=["--auth=" + password])  # noqa: F821
else:
    print("ota_upload.py: OTA_PASSWORD not found in include/secrets.h; the device will refuse the upload")

if not env.subst("$UPLOAD_PORT"):  # noqa: F821 (--upload-port on the command line wins)
    port = read_define(secrets, "OTA_UPLOAD_PORT")
    if port:
        env.Replace(UPLOAD_PORT=port)  # noqa: F821
