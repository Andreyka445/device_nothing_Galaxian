#!/usr/bin/env python3
"""Build un-AVB-footered Android boot.img v4 for Nothing Phone (3a) Lite (MT6878):
- Header v4 with kernel_size = len(u-boot-vik.lz4) (LZ4 legacy for stock LK)
- Offset 0x1000: u-boot-vik.lz4
- Offset 0x201000: GLXK header + LZ4F mainline Linux Image + mainline native DTB
AVB hash footer is added by AOSP build system via BOARD_PREBUILT_BOOTIMAGE.
"""
import argparse
from pathlib import Path
import struct
import subprocess

GLXK_MAGIC = 0x4B584C47  # "GLXK"
BUNDLE_OFFSET = 0x200000  # 2 MiB inside kernel region (file offset 0x201000)
COMP_LZ4F = 1
PAGE_SIZE = 4096

def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--uboot-lz4", required=True, type=Path)
    p.add_argument("--kernel", required=True, type=Path)
    p.add_argument("--dtb", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    args = p.parse_args()

    uboot_lz4 = args.uboot_lz4.read_bytes()
    if uboot_lz4[:4] != b"\x02\x21\x4c\x18":
        raise SystemExit(f"Expected LZ4 legacy magic in {args.uboot_lz4}")
    if len(uboot_lz4) > BUNDLE_OFFSET:
        raise SystemExit(f"u-boot lz4 ({len(uboot_lz4)}) exceeds 0x{BUNDLE_OFFSET:x}")

    raw_kernel = args.kernel.read_bytes()
    dtb = args.dtb.read_bytes()
    res = subprocess.run(
        ["lz4", "-c", "-9", "--no-frame-crc", str(args.kernel)],
        check=True,
        stdout=subprocess.PIPE,
    )
    payload = res.stdout

    # Android boot image v4 header (1584 bytes, padded to 4096)
    hdr = bytearray(PAGE_SIZE)
    struct.pack_into("<8sIIII", hdr, 0, b"ANDROID!", len(uboot_lz4), 0, 0, 1584)
    struct.pack_into("<I", hdr, 40, 4)  # header_version = 4

    glxk_hdr = struct.pack("<IIIII", GLXK_MAGIC, len(payload), len(raw_kernel), COMP_LZ4F, len(dtb))
    out = bytearray(hdr)
    out += uboot_lz4
    out += bytes(BUNDLE_OFFSET - len(uboot_lz4))
    out += glxk_hdr
    out += payload
    out += dtb
    # Pad to 4096-byte page boundary
    rem = len(out) % PAGE_SIZE
    if rem:
        out += bytes(PAGE_SIZE - rem)

    args.output.write_bytes(out)
    print(f"Wrote {args.output}: total={len(out)} uboot_lz4={len(uboot_lz4)} glxk_payload={len(payload)} dtb={len(dtb)}")

if __name__ == "__main__":
    main()
