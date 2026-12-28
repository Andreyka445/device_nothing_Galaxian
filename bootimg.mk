#
# Inline U-Boot + Linux 7.4 (Galaxian-BlackPearl) + MTK Wi-Fi modules + boot.img v4
#

GALAXIAN_DEVICE_PATH := device/nothing/Galaxian
GALAXIAN_UBOOT_SRC := $(abspath bootable/u-boot-Galaxian)
GALAXIAN_KERNEL_SRC := $(abspath kernel/nothing/Galaxian)
GALAXIAN_MODULES_SRC := $(abspath kernel/nothing/Galaxian-modules)

GALAXIAN_UBOOT_OUT := $(abspath $(TARGET_OUT_INTERMEDIATES)/GALAXIAN_UBOOT_OBJ)
GALAXIAN_UBOOT_LZ4 := $(TARGET_OUT_INTERMEDIATES)/GALAXIAN_UBOOT_OBJ/u-boot-Galaxian.lz4

GALAXIAN_KERNEL_OUT := $(abspath $(TARGET_OUT_INTERMEDIATES)/GALAXIAN_KERNEL_OBJ)
GALAXIAN_KERNEL_ARTIFACTS := $(TARGET_OUT_INTERMEDIATES)/GALAXIAN_KERNEL_OBJ/artifacts
GALAXIAN_KERNEL_IMAGE := $(GALAXIAN_KERNEL_ARTIFACTS)/Image
GALAXIAN_KERNEL_DTB := $(GALAXIAN_KERNEL_ARTIFACTS)/mt6878-nothing-galaxian-native.dtb
GALAXIAN_MODS_STAGING := $(GALAXIAN_KERNEL_ARTIFACTS)/modules
GALAXIAN_KERNEL_STAMP := $(GALAXIAN_KERNEL_ARTIFACTS)/.kernel_modules_stamp

GALAXIAN_WIFI_MODULES := \
    rfkill.ko \
    cfg80211.ko \
    connadp.ko \
    conninfra.ko \
    connfem.ko \
    wmtWifi.ko \
    wlan_drv_gen4m_6878.ko \
    bluetooth.ko \
    bt_drv_6878.ko \
    ccci_util_lib.ko \
    ccci_auxadc.ko \
    ccmni.ko \
    ccci_md_all.ko \
    ccci_ccif.ko \
    ccci_cldma.ko \
    ccci_dpmaif.ko \
    snd-timer.ko \
    snd-pcm.ko \
    snd-soc-core.ko \
    mtk-spmi-pmic-adc.ko \
    nvmem-mt635x-efuse.ko \
    mt6685-core.ko \
    mt6685-audclk.ko \
    mtk-afe-external.ko \
    mtk-sp-spk-amp.ko \
    tms-nfc.ko \
    snd-soc-mtk-common.ko \
    snd-soc-tfa9873.ko \
    snd-soc-mt6369.ko \
    snd-soc-mt6878-afe.ko \
    mt6878-mt6369.ko \
    v4l2-cci.ko \
    videobuf2-common.ko \
    videobuf2-memops.ko \
    videobuf2-dma-contig.ko \
    videobuf2-v4l2.ko \
    mtk-seninf.ko \
    mt6878-camsv.ko \
    s5kgn9.ko \
    gc16b3.ko \
    gc08a3.ko \
    gc02m1.ko

$(GALAXIAN_UBOOT_LZ4): $(GALAXIAN_DEVICE_PATH)/tools/build_uboot_inline.sh
	$(call pretty,"Inline U-Boot (u-boot-Galaxian): $@")
	@bash $(GALAXIAN_DEVICE_PATH)/tools/build_uboot_inline.sh \
		"$(GALAXIAN_UBOOT_SRC)" \
		"$(GALAXIAN_UBOOT_OUT)" \
		"$(abspath $@)"

$(GALAXIAN_KERNEL_STAMP): $(GALAXIAN_DEVICE_PATH)/tools/build_kernel_inline.sh
	$(call pretty,"Inline Kernel (7.4.0-rc7-Galaxian-BlackPearl) & Wi-Fi modules")
	@bash $(GALAXIAN_DEVICE_PATH)/tools/build_kernel_inline.sh \
		"$(GALAXIAN_KERNEL_SRC)" \
		"$(GALAXIAN_KERNEL_OUT)" \
		"$(GALAXIAN_MODULES_SRC)" \
		"$(abspath $(GALAXIAN_KERNEL_IMAGE))" \
		"$(abspath $(GALAXIAN_KERNEL_DTB))" \
		"$(abspath $(GALAXIAN_MODS_STAGING))"
	@touch $@

define galaxian-install-module
$(TARGET_OUT_VENDOR)/etc/modules/$(1): $(GALAXIAN_KERNEL_STAMP)
	@mkdir -p $$(dir $$@)
	@cp -f $(GALAXIAN_MODS_STAGING)/$(1) $$@
$$(call declare-0p-target,$(TARGET_OUT_VENDOR)/etc/modules/$(1),)
ALL_DEFAULT_INSTALLED_MODULES += $(TARGET_OUT_VENDOR)/etc/modules/$(1)
endef

$(foreach m,$(GALAXIAN_WIFI_MODULES),$(eval $(call galaxian-install-module,$(m))))

$(PRODUCT_OUT)/kernel: $(GALAXIAN_KERNEL_STAMP)
	@mkdir -p $(dir $@)
	@cp -f $(GALAXIAN_KERNEL_IMAGE) $@

$(INSTALLED_BOOTIMAGE_TARGET): $(GALAXIAN_UBOOT_LZ4) $(GALAXIAN_KERNEL_STAMP) $(AVBTOOL) $(GALAXIAN_DEVICE_PATH)/tools/make_galaxian_boot_img.py
	$(call pretty,"Target Galaxian inline boot image: $@")
	@mkdir -p $(dir $@)
	@PATH="/usr/bin:/bin:$$PATH" python3 $(GALAXIAN_DEVICE_PATH)/tools/make_galaxian_boot_img.py \
		--uboot-lz4 $(GALAXIAN_UBOOT_LZ4) \
		--kernel $(GALAXIAN_KERNEL_IMAGE) \
		--dtb $(GALAXIAN_KERNEL_DTB) \
		--output $@
	$(AVBTOOL) add_hash_footer \
		--image $@ \
		--partition_size $(BOARD_BOOTIMAGE_PARTITION_SIZE) \
		--partition_name boot \
		--hash_algorithm sha256

$(call declare-container-license-metadata,$(INSTALLED_BOOTIMAGE_TARGET),SPDX-license-identifier-GPL-2.0-only SPDX-license-identifier-Apache-2.0,restricted notice,$(BUILD_SYSTEM)/LINUX_KERNEL_COPYING build/soong/licenses/LICENSE,"Boot Image",boot)
$(call declare-container-license-deps,$(INSTALLED_BOOTIMAGE_TARGET),$(INTERNAL_BOOTIMAGE_FILES),$(PRODUCT_OUT)/:/)

UNMOUNTED_NOTICE_VENDOR_DEPS += $(INSTALLED_BOOTIMAGE_TARGET)
