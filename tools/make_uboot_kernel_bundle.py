#!/usr/bin/env python3
"""Bundle LZ4-legacy ARM64-headed u-boot.bin + GLXK-headed LZ4F mainline Linux Image for Android boot.img v4."""

import argparse
from pathlib import Path
import struct
import subprocess

GLXK_MAGIC = 0x4B584C47  # "GLXK"
BUNDLE_OFFSET = 0x200000  # 2 MiB
COMP_NONE = 0
COMP_LZ4F = 1


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--uboot", required=True, type=Path)
    p.add_argument("--kernel", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--uncompressed", action="store_true")
    p.add_argument("--raw-uboot", action="store_true")
    args = p.parse_args()

    uboot_raw = args.uboot.read_bytes()
    if uboot_raw[56:60] != b"ARMd":
        raise SystemExit(f"u-boot.bin missing ARMd header at 0x38: {uboot_raw[56:64]!r}")

    if args.raw_uboot:
        uboot = uboot_raw
    else:
        res_u = subprocess.run(
            ["lz4", "-l", "-9", "-c", str(args.uboot)],
            check=True,
            stdout=subprocess.PIPE,
        )
        uboot = res_u.stdout
        if uboot[:4] != b"\x02\x21\x4c\x18":
            raise SystemExit(f"Expected LZ4 legacy magic, got {uboot[:4].hex()}")

    if len(uboot) + 4 > BUNDLE_OFFSET:
        raise SystemExit(f"uboot ({len(uboot)}) exceeds 0x{BUNDLE_OFFSET:x}")

    raw_kernel = args.kernel.read_bytes()
    if args.uncompressed:
        payload = raw_kernel
        comp = COMP_NONE
    else:
        res = subprocess.run(
            ["lz4", "-c", "-9", "--no-frame-crc", str(args.kernel)],
            check=True,
            stdout=subprocess.PIPE,
        )
        payload = res.stdout
        comp = COMP_LZ4F

    hdr = struct.pack("<IIII", GLXK_MAGIC, len(payload), len(raw_kernel), comp)
    out = uboot + bytes(BUNDLE_OFFSET - len(uboot)) + hdr + payload
    args.output.write_bytes(out)
    print(
        f"uboot_raw={len(uboot_raw)} uboot_lz4={len(uboot)} kernel_raw={len(raw_kernel)} "
        f"payload={len(payload)} comp={comp} total={len(out)}"
    )


if __name__ == "__main__":
    main()
