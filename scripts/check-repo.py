"""Inspect Git objects, the index, and local changes. Report paths only."""
import os
from pathlib import Path
import re
import subprocess


unsafe_path = re.compile(
    r"(^|/)(secrets\.h|\.env(?:\.(?!example$).+)?|[^/]+\.(?:elf|bin|pem|key))$", re.I
)
credentials = re.compile(
    rb"-----BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY-----|"
    rb"\bsk-(?:proj-|ant-)?[A-Za-z0-9_-]{24,}|\bgh[pousr]_[A-Za-z0-9]{36,}|"
    rb"(?:wifi_(?:ssid|pass(?:word)?)|api_key|access_token)\s*(?:=|:)\s*[\"'][^\"'\r\n]{3,}[\"']",
    re.I,
)


def git(*args):
    return subprocess.check_output(["git", *args])


flagged = set()
blob_paths = {}
blocked_objects = set()


def check_path(name, oid=None):
    if unsafe_path.search(name):
        flagged.add(name)
        if oid:
            blocked_objects.add(oid)
        return False
    return True


# Read path metadata first so prohibited files never need to be opened.
for record in git("ls-files", "-z", "-s").split(b"\0"):
    if record:
        metadata, filename = record.split(b"\t", 1)
        mode, oid, _stage = metadata.split()
        name = os.fsdecode(filename)
        if check_path(name, oid) and mode in (b"100644", b"100755"):
            blob_paths[oid] = name
        if mode == b"120000":
            flagged.add(name)

for record in git("rev-list", "--objects", "HEAD").splitlines():
    oid, space, filename = record.partition(b" ")
    if space:
        name = os.fsdecode(filename)
        if check_path(name, oid):
            blob_paths.setdefault(oid, name)

for oid, name in blob_paths.items():
    if oid not in blocked_objects and git("cat-file", "-t", oid).strip() == b"blob":
        if credentials.search(git("cat-file", "blob", oid)):
            flagged.add(name)

for encoded in git("ls-files", "-z", "--cached", "--others", "--exclude-standard").split(b"\0"):
    if encoded:
        name = os.fsdecode(encoded)
        path = Path(name)
        if not check_path(name):
            continue
        if path.is_symlink() or (path.is_file() and credentials.search(path.read_bytes())):
            flagged.add(name)

if flagged:
    raise SystemExit("Review these repository paths:\n" + "\n".join(sorted(flagged)))
for filename in ("firmware/node/include/secrets.h", "firmware/node/.pio/build/polyglot/firmware.bin"):
    subprocess.run(["git", "check-ignore", "-q", filename], check=True)
print("Git history, index, working-tree credential patterns and firmware ignore checks passed.")
