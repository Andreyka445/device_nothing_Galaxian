### Device Tree for the Nothing Phone (3a) Lite [galaxian]

The Nothing Phone (3a) Lite (codenamed _"Galaxian"_) is a mid-range smartphone from Nothing released in late 2025.

This bracnh of tree using Linux Mainline kernel, lineage-24.0-prebuilt will no longer support, next lineage-24.2 will be shipped only with Mainline kernel.

## Device specifications

Basic   | Spec Sheet
-------:|:-------------------------
CPU     | 4x ARM Cortex-A78 @ 2.50 GHz | 4x ARM Cortex-A55 @ 2.00 GHz
Chipset | Mediatek Dimensity 7300 Pro
GPU     | Mali-G615 MP2
Memory  | 8 GB RAM
Shipped Android Version | 15
Storage | 128 / 256 GB
Battery | 5000 mAh
Display | 1084 x 2392 pixels, 6.77 inches, 60/120 hz

![Nothing Phone (3a) Lite](https://4pda.to/forum/dl/post/34278358/Nothing_%283a%29_Lite_%2804%29.jpg)

Required repos💫:

Vendor tree: https://github.com/Andreyka445/vendor_nothing_galaxian

kernel tree: https://github.com/Linux-Mainline-for-Galaxian/kernel_nothing_Galaxian

Kernel modules: https://github.com/Linux-Mainline-for-Galaxian/kernel_nothing_Galaxian-modules

bootable/u-boot: https://github.com/Linux-Mainline-for-Galaxian/u-boot

drm: https://github.com/LineageOS/android_external_drm_hwcomposer-upstream

minigbm: https://github.com/Linux-Mainline-for-Galaxian/android_external_minigbm-upstream

mesa: https://github.com/Linux-Mainline-for-Galaxian/android_external_mesa

prebuilts/mesa-build-dep: https://github.com/LineageOS/android_prebuilts_mesa-build-dep

libdisplay: https://github.com/LineageOS/android_external_libdisplay-info-upstream

common mainline tree: https://github.com/LineageOS/android_device_mainline_common

hw/mtk: https://github.com/Nothing-Phone-3a-Lite/hardware_mediatek

sepolicy: https://github.com/Nothing-Phone-3a-Lite/device_mediatek_sepolicy_vndr

Dolby: https://github.com/samakshkambxj/hardware_dolby

Happy Building🌜

```
#
# Copyright (C) The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#
```
