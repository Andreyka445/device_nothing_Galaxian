#!/usr/bin/env bash
set -euo pipefail

UBOOT_SRC="$1"
UBOOT_OUT="$2"
OUT_LZ4="$3"

export PATH="/usr/bin:/bin:${PATH:-}"
JOBS="$(nproc --all)"

mkdir -p "$UBOOT_OUT" "$(dirname "$OUT_LZ4")"

make -C "$UBOOT_SRC" O="$UBOOT_OUT" ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- \
    mt6878_galaxian_defconfig > /dev/null
"$UBOOT_SRC/scripts/config" --file "$UBOOT_OUT/.config" --disable TOOLS_MKEFICAPSULE
make -C "$UBOOT_SRC" O="$UBOOT_OUT" ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- \
    olddefconfig > /dev/null
make -C "$UBOOT_SRC" O="$UBOOT_OUT" ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- \
    -j"$JOBS" u-boot.bin

lz4 -l -9 -f "$UBOOT_OUT/u-boot.bin" "$OUT_LZ4"
