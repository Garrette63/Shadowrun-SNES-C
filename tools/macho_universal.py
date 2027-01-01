#!/usr/bin/env python3
"""Combine thin 64-bit Mach-O binaries into one universal (fat) binary."""

import struct
import sys

MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGIC = 0xCAFEBABE
FAT_ALIGN = 14  # 16 KiB slice alignment, as used by Apple's lipo


def align_up(value, alignment):
    return (value + alignment - 1) & ~(alignment - 1)


def read_thin(path):
    data = open(path, "rb").read()
    if len(data) < 32:
        raise SystemExit(f"{path}: too small to be a Mach-O binary")
    magic, cputype, cpusubtype = struct.unpack_from("<Iii", data, 0)
    if magic != MH_MAGIC_64:
        raise SystemExit(f"{path}: expected a 64-bit Mach-O file")
    return data, cputype, cpusubtype & 0xFFFFFFFF


def main(argv):
    if len(argv) < 4:
        raise SystemExit(
            f"usage: {argv[0]} OUTPUT THIN_MACHO [THIN_MACHO ...]")
    output = argv[1]
    slices = []
    seen = set()
    for path in argv[2:]:
        data, cputype, cpusubtype = read_thin(path)
        if cputype in seen:
            raise SystemExit(f"{path}: duplicate CPU type 0x{cputype & 0xFFFFFFFF:08x}")
        seen.add(cputype)
        slices.append((cputype, cpusubtype, data, path))

    slices.sort(key=lambda item: item[0])
    header_size = 8 + 20 * len(slices)
    entries = []
    payload = bytearray()
    cursor = header_size
    for cputype, cpusubtype, data, _path in slices:
        offset = align_up(cursor, 1 << FAT_ALIGN)
        payload.extend(b"\0" * (offset - cursor))
        entries.append((cputype, cpusubtype, offset, len(data)))
        payload.extend(data)
        cursor = offset + len(data)

    out = bytearray(struct.pack(">II", FAT_MAGIC, len(slices)))
    for cputype, cpusubtype, offset, size in entries:
        out.extend(struct.pack(">IIIII", cputype & 0xFFFFFFFF,
                               cpusubtype & 0xFFFFFFFF, offset, size,
                               FAT_ALIGN))
    out.extend(payload)
    with open(output, "wb") as f:
        f.write(out)
    print(f"wrote {output}: {len(slices)} slices, {len(out)} bytes")


if __name__ == "__main__":
    main(sys.argv)
