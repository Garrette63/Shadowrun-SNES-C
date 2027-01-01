#!/usr/bin/env python3
"""Write the update manifest for a staged release package.

Usage: make_update_manifest.py PACKAGE_DIR [OUTPUT]

The manifest is a deterministic list of "sha256  relative/path" lines for all
program/content files in the package.  User files (saves, config, extracted
data, savestates, ROMs) and updater control files are never included.
"""

import hashlib
import os
import sys

MANIFEST_NAME = ".sr-update-manifest"
CONTROL_PREFIX = ".sr-update-"
PROTECTED_TOP = {
    "saves",
    "smk_config.ini",
    "extracted_data",
    "savestates",
    "shadowrun (usa).sfc",
    "shadowrun.log",
}


def is_protected(rel):
    first = rel.split("/", 1)[0].lower()
    if first in PROTECTED_TOP:
        return True
    if first.endswith(".sfc") or first.endswith(".smc"):
        return True
    if first.startswith(CONTROL_PREFIX):
        return True
    return False


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main(argv):
    if len(argv) not in (2, 3):
        raise SystemExit(f"usage: {argv[0]} PACKAGE_DIR [OUTPUT]")
    package_dir = argv[1]
    output = argv[2] if len(argv) == 3 else os.path.join(
        package_dir, MANIFEST_NAME)
    rows = []
    for dirpath, dirs, names in os.walk(package_dir):
        dirs.sort()
        for name in sorted(names):
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, package_dir).replace(os.sep, "/")
            if is_protected(rel):
                continue
            rows.append((rel, digest(full)))
    if not rows:
        raise SystemExit(f"no package files found under {package_dir}")
    rows.sort()
    with open(output, "w", encoding="utf-8", newline="\n") as f:
        for rel, h in rows:
            f.write(f"{h}  {rel}\n")
    print(f"{len(rows)} files")


if __name__ == "__main__":
    main(sys.argv)
