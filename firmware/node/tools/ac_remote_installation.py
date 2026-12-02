"""Give both roles the same private installation key and Bluetooth access code."""
import os
import re
import secrets
import tempfile
from pathlib import Path

Import("env")  # supplied by PlatformIO

directory = Path(env.subst("$PROJECT_DIR")).resolve().parents[1] / "data" / "ac-remote"
directory.mkdir(mode=0o700, parents=True, exist_ok=True)
header = directory / "installation.h"
if not header.exists():
    # Publish a complete header even if two builds start together.
    with tempfile.NamedTemporaryFile(mode="w", dir=directory, delete=False) as tmp:
        tmp.write("#pragma once\n")
        tmp.write(f'#define POLYGLOT_AC_PAIR_KEY_HEX "{secrets.token_hex(32)}"\n')
        tmp.write(f'#define POLYGLOT_AC_ACCESS_CODE "{secrets.randbelow(1000000):06d}"\n')
    try:
        os.link(tmp.name, header)
    except FileExistsError:
        pass
    finally:
        os.unlink(tmp.name)
text = header.read_text()
if not (re.search(r'^#define POLYGLOT_AC_PAIR_KEY_HEX "[0-9a-fA-F]{64}"$', text, re.M)
        and re.search(r'^#define POLYGLOT_AC_ACCESS_CODE "[0-9]{6}"$', text, re.M)):
    raise ValueError(f"Invalid AC installation settings in {header}")
env.Append(CCFLAGS=["-include", str(header)])
