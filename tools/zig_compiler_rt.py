#!/usr/bin/env python3
"""Locate Zig's cached compiler_rt archive for a macOS Mach-O architecture.

Zig generates the target-specific compiler_rt archive on demand when it compiles
for a target.  The release pipeline uses it when invoking ld64.lld directly
(rust-lld) to link the macOS slices.
"""

import glob
import json
import os
import struct
import subprocess
import sys

CPU_TYPE_X86_64 = 0x01000007
CPU_TYPE_ARM64 = 0x0100000C
ARCH_TO_CPU = {
    "x86_64": CPU_TYPE_X86_64,
    "arm64": CPU_TYPE_ARM64,
    "aarch64": CPU_TYPE_ARM64,
}
MH_MAGIC_64 = 0xFEEDFACF


def zig_cache_dir(zig):
    try:
        env = json.loads(subprocess.check_output([zig, "env"], text=True))
        return env.get("global_cache_dir", "")
    except Exception:
        return ""


def archive_object_cpu(path):
    names = subprocess.check_output(["ar", "t", path], text=True,
                                    stderr=subprocess.DEVNULL).splitlines()
    for name in names:
        if "SYMDEF" in name or not name.strip():
            continue
        try:
            data = subprocess.check_output(["ar", "p", path, name],
                                           stderr=subprocess.DEVNULL)
        except Exception:
            continue
        if len(data) >= 8 and struct.unpack_from("<I", data, 0)[0] == MH_MAGIC_64:
            return struct.unpack_from("<I", data, 4)[0]
    return None


def main(argv):
    if len(argv) != 3:
        raise SystemExit(f"usage: {argv[0]} ZIG ARCH(x86_64|arm64)")
    zig, arch = argv[1], argv[2]
    want = ARCH_TO_CPU.get(arch)
    if want is None:
        raise SystemExit(f"unsupported arch: {arch}")
    override = os.environ.get("ZIG_COMPILER_RT_" + arch.upper())
    if override and os.path.isfile(override):
        print(override)
        return
    cache = os.environ.get("ZIG_GLOBAL_CACHE_DIR") or zig_cache_dir(zig)
    candidates = glob.glob(os.path.join(cache, "o", "*", "libcompiler_rt.a"))
    # Prefer the newest candidates created by recent target builds.
    candidates.sort(key=lambda p: os.path.getmtime(p), reverse=True)
    for path in candidates:
        try:
            if archive_object_cpu(path) == want:
                print(path)
                return
        except Exception:
            continue
    raise SystemExit(
        f"no cached compiler_rt archive for {arch} under {cache}; "
        f"compile a trivial {arch}-macos object with Zig first")


if __name__ == "__main__":
    main(sys.argv)
