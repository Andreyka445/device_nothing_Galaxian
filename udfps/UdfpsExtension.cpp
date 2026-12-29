/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <compositionengine/UdfpsExtension.h>

static constexpr uint32_t UDFPS_DIM_Z_BIT = 0x20000000U;
static constexpr uint32_t UDFPS_TOUCHED_Z_BIT = 0x40000000U;

uint32_t getUdfpsDimZOrder(uint32_t z) {
    return z | UDFPS_DIM_Z_BIT;
}

uint32_t getUdfpsZOrder(uint32_t z, bool touched) {
    return touched ? (z | UDFPS_TOUCHED_Z_BIT) : z;
}

uint64_t getUdfpsUsageBits(uint64_t usageBits, bool /*touched*/) {
    return usageBits;
}
