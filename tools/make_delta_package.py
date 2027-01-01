#!/usr/bin/env python3
"""Populate a delta update staging directory with only changed/new files.

Usage: make_delta_package.py PREV_DIR NEW_DIR OUT_DIR FORCE_EXE
Prints the number of changed/removed entries; writes .sr-update-removes when
files were removed from the new package.
"""

import hashlib
import os
import shutil
import stat
import sys


def walk_files(root):
    files = {}
    for dirpath, _dirs, names in os.walk(root):
        for name in names:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            files[rel] = full
    return files


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def is_exec(path):
    return bool(os.stat(path).st_mode &
                (stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH))


def copy_entry(src, out_root, rel):
    dst = os.path.join(out_root, rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def main(argv):
    if len(argv) != 5:
        raise SystemExit(
            f"usage: {argv[0]} PREV_DIR NEW_DIR OUT_DIR FORCE_EXE")
    prev_dir, new_dir, out_dir, force_exe = argv[1:5]
    prev = walk_files(prev_dir)
    new = walk_files(new_dir)
    os.makedirs(out_dir, exist_ok=True)

    changed = 0
    forced = {force_exe, ".sr-update-manifest"}
    for rel in sorted(new):
        src = new[rel]
        old = prev.get(rel)
        if (rel in forced or old is None or
                digest(old) != digest(src) or is_exec(old) != is_exec(src)):
            copy_entry(src, out_dir, rel)
            changed += 1

    removed = [rel for rel in sorted(prev) if rel not in new]
    if removed:
        with open(os.path.join(out_dir, ".sr-update-removes"), "w") as f:
            for rel in removed:
                f.write(rel + "\n")
    print(changed + len(removed))


if __name__ == "__main__":
    main(sys.argv)
