"""Check tracked files and local changes without emitting matched secret values."""
import os
from pathlib import Path
import re
import subprocess

unsafe_path = re.compile(r"(^|/)(secrets\.h|\.env(?:\.(?!example$).+)?|[^/]+\.(?:elf|bin|pem|key))$", re.I)
credentials = re.compile(
    rb"-----BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY-----|"
    rb"\bsk-(?:proj-|ant-)?[A-Za-z0-9_-]{24,}|\bgh[pousr]_[A-Za-z0-9]{36,}|"
    rb"(?:wifi_(?:ssid|pass(?:word)?)|api_key|access_token)\s*(?:=|:)\s*[\"'][^\"'\r\n]{3,}[\"']",
    re.I,
)
files = subprocess.check_output(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"])
flagged = []
for encoded in files.split(b"\0"):
    if not encoded:
        continue
    path = Path(os.fsdecode(encoded))
    if unsafe_path.search(path.as_posix()):
        flagged.append(str(path))
        continue
    if path.is_symlink():
        flagged.append(str(path))
        continue
    if not path.is_file():
        continue
    contents = path.read_bytes()
    if b"\0" not in contents and credentials.search(contents):
        flagged.append(str(path))
if flagged:
    raise SystemExit("Review these paths for sensitive data or generated firmware:\n" + "\n".join(flagged))
for filename in ("firmware/node/include/secrets.h", "firmware/node/.pio/build/polyglot/firmware.bin"):
    subprocess.run(["git", "check-ignore", "-q", filename], check=True)
print("Repository path, credential-pattern and firmware ignore checks passed.")
