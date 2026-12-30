#!/usr/bin/env bash
set -euo pipefail

KERNEL_SRC="$1"
KERNEL_OUT="$2"
MODULES_SRC="$3"
OUT_IMAGE="$4"
OUT_DTB="$5"
OUT_MODS_DIR="$6"

export PATH="${HOME}/.cargo/bin:/usr/bin:/bin:${PATH:-}"
JOBS="$(nproc --all)"
export KBUILD_BUILD_USER="maintained-by"
export KBUILD_BUILD_HOST="CRAZY-JOKER67"

mkdir -p "$KERNEL_OUT" "$(dirname "$OUT_IMAGE")" "$(dirname "$OUT_DTB")" "$OUT_MODS_DIR"

echo "=== [Galaxian Inline] Configuring Linux 7.4 (Galaxian_android_defconfig) ==="
make -C "$KERNEL_SRC" O="$KERNEL_OUT" LLVM=1 ARCH=arm64 Galaxian_android_defconfig > /dev/null

echo "=== [Galaxian Inline] Building Image, DTB, and in-tree modules (-j${JOBS}) ==="
make -C "$KERNEL_SRC" O="$KERNEL_OUT" LLVM=1 ARCH=arm64 -j"$JOBS" \
    Image mediatek/mt6878-nothing-galaxian-native.dtb modules

KREL="$(cat "$KERNEL_OUT/include/config/kernel.release")"
echo "=== [Galaxian Inline] Kernel release: ${KREL} ==="

cp -f "$KERNEL_OUT/arch/arm64/boot/Image" "$OUT_IMAGE"
cp -f "$KERNEL_OUT/arch/arm64/boot/dts/mediatek/mt6878-nothing-galaxian-native.dtb" "$OUT_DTB"

# Stage out-of-tree MTK Wi-Fi modules into KERNEL_OUT so source tree stays clean
MOD_WORK="$KERNEL_OUT/galaxian-modules"
mkdir -p "$MOD_WORK"
rsync -a --delete --exclude="*.o" --exclude="*.ko" --exclude="*.cmd" \
    --exclude="*.mod" --exclude="*.mod.c" --exclude="*.symvers" --exclude="*.order" \
    "$MODULES_SRC/" "$MOD_WORK/"

DEVMODS="$MOD_WORK/kernel_device_modules-6.1"
CONN="$MOD_WORK/vendor/mediatek/kernel_modules/connectivity"
CONN_ADP="$DEVMODS/drivers/misc/mediatek/connectivity"
KCF="-DCONFIG_MTK_COMBO_CHIP_CONSYS_6878=1 -Wno-error -include ${MOD_WORK}/conn_compat.h"

c_make() {
    local mod="$1"; shift
    make -j"$JOBS" -C "$KERNEL_OUT" M="$mod" \
        LLVM=1 ARCH=arm64 \
        KERNEL_SRC="$KERNEL_SRC" KERNEL_OUT="$KERNEL_OUT" KO_CODE_PATH="$mod" \
        DEVICE_MODULES_PATH="$DEVMODS" TOP="$MOD_WORK" \
        MTK_PLATFORM=mt6878 MTK_PLATFORM_WMT=mt6878 CONFIG_MTK_PLATFORM=mt6878 \
        TARGET_BOARD_PLATFORM_WMT=mt6878 TARGET_BUILD_VARIANT=user \
        CONFIG_ARM64=y CONFIG_MTK_COMBO=y CONFIG_MTK_COMBO_WIFI=m \
        CONFIG_MTK_COMBO_CHIP_CONSYS_6878=y CONFIG_MTK_COMBO_WIFI_HIF=axi \
        CONFIG_MTK_BTIF=n CONFIG_MTK_CONNINFRA=m CONFIG_CONNINFRA_PLAT_BUILD_MODE=module \
        CONFIG_WLAN_DRV_BUILD_IN=n MTK_CONSYS_ADIE=MT6631 \
        KCFLAGS="$KCF" "$@" modules
}

echo "=== [Galaxian Inline] Building out-of-tree Wi-Fi modules (5/5) ==="
c_make "$CONN_ADP" CONFIG_MTK_COMBO=m CONFIG_WLAN_DRV_BUILD_IN=n
SYM="$CONN_ADP/Module.symvers"

c_make "$CONN/conninfra" KBUILD_EXTRA_SYMBOLS="$SYM"
SYM="$SYM $CONN/conninfra/Module.symvers"

c_make "$CONN/connfem" KBUILD_EXTRA_SYMBOLS="$SYM"
SYM="$SYM $CONN/connfem/Module.symvers"

c_make "$CONN/wlan/adaptor" CONNAC_VER=2_0 MODULE_NAME=wmtWifi KBUILD_EXTRA_SYMBOLS="$SYM"
SYM="$SYM $CONN/wlan/adaptor/Module.symvers"

c_make "$CONN/wlan/core/gen4m" MODULE_NAME=wlan_drv_gen4m_6878 WLAN_CHIP_ID=6878 \
    MTK_COMBO_CHIP=CONNAC2X2_SOC7_0 WIFI_IP_SET=1 MTK_ANDROID_WMT=y MTK_ANDROID_EMI=n \
    CONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH=y CONFIG_MTK_WIFI_POWER_THROTTLING=n \
    CONFIG_MODIFY_TX_POWER_BY_BAT_VOLT=n KBUILD_EXTRA_SYMBOLS="$SYM"


echo "=== [Galaxian Inline] Building out-of-tree Bluetooth module (1/1) ==="
c_make "$CONN/bt/mt66xx/6878" BT_PLATFORM=6878 LOG_TAG=bt_drv_6878 USE_DEVICE_NODE=1 KBUILD_EXTRA_SYMBOLS="$SYM"

echo "=== [Galaxian Inline] Building out-of-tree Modem modules (7/7) ==="
make -j"$JOBS" -C "$KERNEL_OUT" M="$DEVMODS/drivers/misc/mediatek/ccci_util" \
    LLVM=1 ARCH=arm64 DEVICE_MODULES_PATH="$DEVMODS" \
    CONFIG_MTK_ECCCI_DRIVER=m CONFIG_MTK_ECCCI_UTIL=m \
    KCFLAGS="-Wno-error -I$DEVMODS/drivers/misc/mediatek/include" modules

make -j"$JOBS" -C "$KERNEL_OUT" M="$DEVMODS/drivers/misc/mediatek/ccmni" \
    LLVM=1 ARCH=arm64 DEVICE_MODULES_PATH="$DEVMODS" \
    CONFIG_MTK_NET_CCMNI=m \
    KBUILD_EXTRA_SYMBOLS="$DEVMODS/drivers/misc/mediatek/ccci_util/Module.symvers" \
    KCFLAGS="-Wno-error" modules

make -j"$JOBS" -C "$KERNEL_OUT" M="$DEVMODS/drivers/misc/mediatek/eccci" \
    LLVM=1 ARCH=arm64 DEVICE_MODULES_PATH="$DEVMODS" \
    CONFIG_MTK_ECCCI_DRIVER=m CONFIG_MTK_ECCCI_CLDMA=m CONFIG_MTK_ECCCI_CCIF=m \
    CONFIG_MTK_ECCCI_DPMAIF=m CONFIG_MTK_ECCCI_C2K=y CONFIG_MTK_ECCCI_C2K_USB=n \
    CONFIG_DEVICE_MODULES_MEDIATEK_MT6577_AUXADC=m \
    KBUILD_EXTRA_SYMBOLS="$DEVMODS/drivers/misc/mediatek/ccci_util/Module.symvers $DEVMODS/drivers/misc/mediatek/ccmni/Module.symvers" \
    KCFLAGS="-Wno-error" modules


echo "=== [Galaxian Inline] Building out-of-tree Audio modules (11/11) ==="
AC="$MOD_WORK/audio_compat"
ACF="-DSKIP_SB_PBM -DCONFIG_MT6685_AUDCLK_MODULE=1 -DCONFIG_MTK_ECCCI_DRIVER_MODULE=1 -I$AC/compat_inc -I$DEVMODS/include -I$DEVMODS/drivers/misc/mediatek/include -I$DEVMODS/drivers/misc/mediatek/include/mt-plat -DCONFIG_MTK_COMBO_CHIP_CONSYS_6878=1 -Wno-error -Wno-error=format -Wno-error=missing-prototypes -include $AC/compat_audio_74.h"

a_make() {
    local mod="$1"; shift
    make -j"$JOBS" -C "$KERNEL_OUT" M="$mod" \
        LLVM=1 ARCH=arm64 \
        KERNEL_SRC="$KERNEL_SRC" KERNEL_OUT="$KERNEL_OUT" \
        DEVICE_MODULES_PATH="$DEVMODS" \
        MTK_PLATFORM=mt6878 \
        CONFIG_ARM64=y \
        CONFIG_DEVICE_MODULES_SND_SOC_MEDIATEK=m \
        CONFIG_SND_SOC_MTK_SRAM=m \
        CONFIG_SND_SOC_MTK_SMART_PHONE=m \
        CONFIG_MFD_MT6685=m \
        CONFIG_MT6685_AUDCLK=m \
        CONFIG_DEVICE_MODULES_SND_SOC_MT6369=m \
        CONFIG_DEVICE_MODULES_SND_SOC_MT6878=m \
        CONFIG_DEVICE_MODULES_SND_SOC_MT6878_MT6369=m \
        CONFIG_MEDIATEK_SPMI_PMIC_ADC=m \
        CONFIG_MT635X_EFUSE=m \
        CONFIG_SND_SOC_MT6369_ACCDET=n \
        CONFIG_SND_SOC_TFA9874=n \
        KCFLAGS="$ACF" "$@"
}

a_make "$DEVMODS/drivers/iio/adc" modules
a_make "$DEVMODS/drivers/nvmem" modules
a_make "$DEVMODS/drivers/mfd" mt6685-core.ko mt6685-audclk.ko
ASYM="$DEVMODS/drivers/iio/adc/Module.symvers $DEVMODS/drivers/nvmem/Module.symvers $DEVMODS/drivers/mfd/Module.symvers"

ASYM="$ASYM $DEVMODS/drivers/misc/mediatek/ccci_util/Module.symvers $DEVMODS/drivers/misc/mediatek/eccci/Module.symvers"
a_make "$DEVMODS/sound/soc/mediatek/common" CONFIG_MTK_ECCCI_DRIVER=m KBUILD_EXTRA_SYMBOLS="$ASYM" modules
ASYM="$ASYM $DEVMODS/sound/soc/mediatek/common/Module.symvers"

a_make "$DEVMODS/sound/soc/codecs/tfa9873" CONFIG_SND_SOC_TFA9873=m KBUILD_EXTRA_SYMBOLS="$ASYM" modules
ASYM="$ASYM $DEVMODS/sound/soc/codecs/tfa9873/Module.symvers"

a_make "$DEVMODS/sound/soc/codecs" KBUILD_EXTRA_SYMBOLS="$ASYM" modules
ASYM="$ASYM $DEVMODS/sound/soc/codecs/Module.symvers"

a_make "$DEVMODS/sound/soc/mediatek/mt6878" KBUILD_EXTRA_SYMBOLS="$ASYM" modules

for ko in \
    "$KERNEL_OUT/net/rfkill/rfkill.ko" \
    "$KERNEL_OUT/net/wireless/cfg80211.ko" \
    "$CONN_ADP/connadp.ko" \
    "$CONN/conninfra/conninfra.ko" \
    "$CONN/connfem/connfem.ko" \
    "$CONN/wlan/adaptor/wmtWifi.ko" \
    "$CONN/wlan/core/gen4m/wlan_drv_gen4m_6878.ko" \
    "$KERNEL_OUT/net/bluetooth/bluetooth.ko" \
    "$CONN/bt/mt66xx/6878/bt_drv_6878.ko" \
    "$DEVMODS/drivers/misc/mediatek/ccci_util/ccci_util_lib.ko" \
    "$DEVMODS/drivers/misc/mediatek/eccci/ccci_auxadc.ko" \
    "$DEVMODS/drivers/misc/mediatek/ccmni/ccmni.ko" \
    "$DEVMODS/drivers/misc/mediatek/eccci/ccci_md_all.ko" \
    "$DEVMODS/drivers/misc/mediatek/eccci/hif/ccci_ccif.ko" \
    "$DEVMODS/drivers/misc/mediatek/eccci/hif/ccci_cldma.ko" \
    "$DEVMODS/drivers/misc/mediatek/eccci/hif/ccci_dpmaif.ko" \
    "$KERNEL_OUT/sound/core/snd-timer.ko" \
    "$KERNEL_OUT/sound/core/snd-pcm.ko" \
    "$KERNEL_OUT/sound/soc/snd-soc-core.ko" \
    "$DEVMODS/drivers/iio/adc/mtk-spmi-pmic-adc.ko" \
    "$DEVMODS/drivers/nvmem/nvmem-mt635x-efuse.ko" \
    "$DEVMODS/drivers/mfd/mt6685-core.ko" \
    "$DEVMODS/drivers/mfd/mt6685-audclk.ko" \
    "$DEVMODS/sound/soc/mediatek/common/mtk-afe-external.ko" \
    "$DEVMODS/sound/soc/mediatek/common/mtk-sp-spk-amp.ko" \
    "$DEVMODS/sound/soc/mediatek/common/snd-soc-mtk-common.ko" \
    "$DEVMODS/sound/soc/codecs/tfa9873/snd-soc-tfa9873.ko" \
    "$DEVMODS/sound/soc/codecs/snd-soc-mt6369.ko" \
    "$DEVMODS/sound/soc/mediatek/mt6878/snd-soc-mt6878-afe.ko" \
    "$DEVMODS/sound/soc/mediatek/mt6878/mt6878-mt6369.ko" \
    "$KERNEL_OUT/drivers/media/v4l2-core/v4l2-cci.ko" \
    "$KERNEL_OUT/drivers/media/common/videobuf2/videobuf2-common.ko" \
    "$KERNEL_OUT/drivers/media/common/videobuf2/videobuf2-memops.ko" \
    "$KERNEL_OUT/drivers/media/common/videobuf2/videobuf2-dma-contig.ko" \
    "$KERNEL_OUT/drivers/media/common/videobuf2/videobuf2-v4l2.ko" \
    "$KERNEL_OUT/drivers/media/platform/mediatek/camsv/mtk-seninf.ko" \
    "$KERNEL_OUT/drivers/media/platform/mediatek/camsv/mt6878-camsv.ko" \
    "$KERNEL_OUT/drivers/media/i2c/s5kgn9.ko" \
    "$KERNEL_OUT/drivers/media/i2c/gc16b3.ko" \
    "$KERNEL_OUT/drivers/media/i2c/gc08a3.ko" \
    "$KERNEL_OUT/drivers/media/i2c/gc02m1.ko" \
    "$KERNEL_OUT/drivers/nfc/tms-nfc.ko"; do
    base="$(basename "$ko")"
    cp -f "$ko" "$OUT_MODS_DIR/$base"
    llvm-strip --strip-debug "$OUT_MODS_DIR/$base"
done

echo "=== [Galaxian Inline] Staged modules ==="
ls -lh "$OUT_MODS_DIR"/*.ko
