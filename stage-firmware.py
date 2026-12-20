#!/usr/bin/env python3
"""Stage only the allowlisted firmware that matches the private input checksums."""
import argparse
import hashlib
from pathlib import Path
import shutil

arg = argparse.ArgumentParser(description=__doc__)
arg.add_argument("firmware", type=Path, help="Local firmware directory containing qcom/")
args = arg.parse_args()
root = Path(__file__).resolve().parent
sums = {path: digest for digest, path in (line.split() for line in (root / "inputs.sha256").read_text().splitlines())}
files = []
for line in (root / "firmware.mk").read_text().splitlines():
    if not line.startswith("PRODUCT_COPY_FILES += "):
        continue
    name = line.split("firmware/",1)[1].split(":")[0]
    src = args.firmware / name
    if hashlib.sha256(src.read_bytes()).hexdigest() != sums["firmware/"+name]:
        raise SystemExit(f"Checksum mismatch for {name}")
    files.append((src, root / "firmware" / name))
if not files:
    raise SystemExit("Empty firmware list")
for src, dest in files:
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dest)
print(f"Staged {len(files)} verified firmware files")
