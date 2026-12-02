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

# Ask one Git process for types and one for contents. Keep at most one blob
# in memory and avoid opening any object associated with a prohibited path.
candidates = [oid for oid in blob_paths if oid not in blocked_objects]
types = subprocess.check_output(
    ["git", "cat-file", "--batch-check=%(objecttype)"],
    input=b"".join(oid + b"\n" for oid in candidates),
).splitlines()
with subprocess.Popen(["git", "cat-file", "--batch"], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as reader:
    for oid, kind in zip(candidates, types, strict=True):
        if kind not in {b"tree", b"commit", b"tag", b"blob"}:
            raise SystemExit("Git object type unavailable during history check")
        if kind != b"blob":
            continue
        reader.stdin.write(oid + b"\n")
        reader.stdin.flush()
        found, obj_type, size = reader.stdout.readline().split()
        if found != oid or obj_type != b"blob":
            raise SystemExit("Git returned an unexpected object during history check")
        data = reader.stdout.read(int(size))
        if len(data) != int(size) or reader.stdout.read(1) != b"\n":
            raise SystemExit("Incomplete Git object during history check")
        if credentials.search(data):
            flagged.add(blob_paths[oid])
    reader.stdin.close()
    if reader.wait():
        raise SystemExit("Git failed during history check")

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
