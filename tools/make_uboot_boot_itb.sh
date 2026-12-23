#!/usr/bin/env bash
set -euo pipefail

LOS_ROOT="${LOS_ROOT:-$HOME/los}"
DEV="$LOS_ROOT/device/nothing/Galaxian"
OUT="$LOS_ROOT/out/target/product/Galaxian"
WORK="$OUT/uboot_boot_work"
OUT_ITB="$OUT/android-boot.itb"

KERNEL="$DEV/prebuilt/Image"
DTB="$DEV/prebuilt/dtb/mt6878-nothing-galaxian-native.dtb"
UNPACK="$LOS_ROOT/system/tools/mkbootimg/unpack_bootimg.py"

for f in "$KERNEL" "$DTB" "$OUT/vendor_boot.img" "$OUT/init_boot.img" "$UNPACK"; do
    if [ ! -f "$f" ]; then
        echo "Missing required file: $f" >&2
        exit 1
    fi
done

rm -rf "$WORK"
mkdir -p "$WORK/vendor_boot" "$WORK/init_boot"

python3 "$UNPACK" --boot_img "$OUT/vendor_boot.img" --out "$WORK/vendor_boot" >/dev/null
python3 "$UNPACK" --boot_img "$OUT/init_boot.img" --out "$WORK/init_boot" >/dev/null

VR="$WORK/vendor_boot/vendor-ramdisk-by-name/ramdisk_"
IR="$WORK/init_boot/ramdisk"
for f in "$VR" "$IR"; do
    if [ ! -e "$f" ]; then
        echo "Missing ramdisk: $f" >&2
        exit 1
    fi
done

(lz4 -dc "$VR"; lz4 -dc "$IR") | lz4 -l -c > "$WORK/normal_ramdisk.lz4"

cat > "$WORK/android-boot.its" <<ITS
/dts-v1/;

/ {
    description = "LineageOS 24.0 Normal Boot (mainline linux-7.4) for Nothing Phone 3a Lite";
    #address-cells = <1>;

    images {
        kernel {
            description = "Linux 7.4 ARM64 Image";
            data = /incbin/("$KERNEL");
            type = "kernel";
            arch = "arm64";
            os = "linux";
            compression = "none";
            load = <0x40080000>;
            entry = <0x40080000>;
        };
        fdt {
            description = "MT6878 Nothing Galaxian Native DTB";
            data = /incbin/("$DTB");
            type = "flat_dt";
            arch = "arm64";
            compression = "none";
            load = <0x47c88000>;
        };
        ramdisk {
            description = "Android Normal Ramdisk (vendor_ramdisk00 + init_boot, LZ4)";
            data = /incbin/("$WORK/normal_ramdisk.lz4");
            type = "ramdisk";
            arch = "arm64";
            os = "linux";
            compression = "none";
            load = <0x58000000>;
        };
    };

    configurations {
        default = "conf";
        conf {
            description = "Galaxian Android Normal Boot";
            kernel = "kernel";
            fdt = "fdt";
            ramdisk = "ramdisk";
        };
    };
};
ITS

dtc -I dts -O dtb -o "$OUT_ITB" "$WORK/android-boot.its"
ls -lh "$WORK/normal_ramdisk.lz4" "$OUT_ITB"
