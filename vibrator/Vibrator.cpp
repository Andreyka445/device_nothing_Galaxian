/*
 * SPDX-FileCopyrightText: 2025 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Vibrator.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <log/log.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <thread>

#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NBITS(x) ((((x) - 1) / BITS_PER_LONG) + 1)
#define TEST_BIT(bit, arr) (((arr)[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

namespace aidl {
namespace android {
namespace hardware {
namespace vibrator {

Vibrator::Vibrator() {
    std::lock_guard<std::mutex> lk(mLock);
    if (!openDeviceLocked()) {
        ALOGW("RT6010 FF_RUMBLE device not ready at boot, will retry on demand");
    }
}

Vibrator::~Vibrator() {
    std::lock_guard<std::mutex> lk(mLock);
    stopLocked();
    if (mFd >= 0) {
        if (mEffectId >= 0) {
            ioctl(mFd, EVIOCRMFF, mEffectId);
            mEffectId = -1;
        }
        close(mFd);
        mFd = -1;
    }
}

bool Vibrator::openDeviceLocked() {
    if (mFd >= 0) return true;

    DIR* dir = opendir("/dev/input");
    if (!dir) {
        ALOGE("Failed to open /dev/input: %s", strerror(errno));
        return false;
    }

    int fallbackFd = -1;
    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        std::string path = std::string("/dev/input/") + ent->d_name;
        int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;

        unsigned long ffBits[NBITS(FF_CNT)] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ffBits)), ffBits) < 0 ||
            !TEST_BIT(FF_RUMBLE, ffBits)) {
            close(fd);
            continue;
        }

        char name[128] = {0};
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        if (strstr(name, "RT6010") != nullptr || strstr(name, "haptic") != nullptr) {
            if (fallbackFd >= 0) close(fallbackFd);
            mFd = fd;
            ALOGI("Opened FF_RUMBLE vibrator %s (%s)", path.c_str(), name);
            closedir(dir);
            return true;
        }

        if (fallbackFd < 0) {
            fallbackFd = fd;
        } else {
            close(fd);
        }
    }
    closedir(dir);

    if (fallbackFd >= 0) {
        mFd = fallbackFd;
        ALOGI("Opened fallback FF_RUMBLE vibrator");
        return true;
    }
    return false;
}

bool Vibrator::playLocked(uint16_t durationMs, float amplitude) {
    if (!openDeviceLocked()) return false;

    constexpr float kMaxScale = 0.50f;
    float clamped = std::clamp(amplitude, 0.05f, 1.0f);
    uint16_t mag = static_cast<uint16_t>(std::lround(clamped * kMaxScale * 0xFFFF));

    struct ff_effect effect {};
    effect.type = FF_RUMBLE;
    effect.id = mEffectId;
    effect.u.rumble.strong_magnitude = mag;
    effect.u.rumble.weak_magnitude = mag;
    effect.replay.length = durationMs;
    effect.replay.delay = 0;

    if (ioctl(mFd, EVIOCSFF, &effect) < 0) {
        ALOGE("EVIOCSFF failed: %s", strerror(errno));
        return false;
    }
    mEffectId = effect.id;

    struct input_event play {};
    play.type = EV_FF;
    play.code = static_cast<uint16_t>(mEffectId);
    play.value = 1;
    if (write(mFd, &play, sizeof(play)) != sizeof(play)) {
        ALOGE("EV_FF play write failed: %s", strerror(errno));
        return false;
    }
    return true;
}

bool Vibrator::stopLocked() {
    if (mFd < 0 || mEffectId < 0) return true;
    struct input_event stop {};
    stop.type = EV_FF;
    stop.code = static_cast<uint16_t>(mEffectId);
    stop.value = 0;
    if (write(mFd, &stop, sizeof(stop)) != sizeof(stop)) {
        ALOGE("EV_FF stop write failed: %s", strerror(errno));
        return false;
    }
    return true;
}

ndk::ScopedAStatus Vibrator::getCapabilities(int32_t* _aidl_return) {
    *_aidl_return = IVibrator::CAP_ON_CALLBACK | IVibrator::CAP_PERFORM_CALLBACK |
                    IVibrator::CAP_AMPLITUDE_CONTROL;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::off() {
    mGen.fetch_add(1);
    std::lock_guard<std::mutex> lk(mLock);
    stopLocked();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::on(int32_t timeoutMs,
                                const std::shared_ptr<IVibratorCallback>& callback) {
    if (timeoutMs <= 0) return off();
    uint16_t dur = static_cast<uint16_t>(std::min<int32_t>(timeoutMs, 30000));
    uint64_t gen = mGen.fetch_add(1) + 1;

    {
        std::lock_guard<std::mutex> lk(mLock);
        if (!playLocked(dur, mAmplitude)) {
            return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_SERVICE_SPECIFIC));
        }
    }

    if (callback != nullptr) {
        std::thread([this, dur, gen, callback] {
            usleep(static_cast<useconds_t>(dur) * 1000);
            if (mGen.load() == gen) {
                callback->onComplete();
            }
        }).detach();
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::perform(Effect effect, EffectStrength es,
                                     const std::shared_ptr<IVibratorCallback>& callback,
                                     int32_t* _aidl_return) {
    float strength = 0.65f;
    switch (es) {
        case EffectStrength::LIGHT:
            strength = 0.35f;
            break;
        case EffectStrength::MEDIUM:
            strength = 0.65f;
            break;
        case EffectStrength::STRONG:
            strength = 1.0f;
            break;
        default:
            return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
    }

    uint16_t durMs = 20;
    bool isDouble = false;
    switch (effect) {
        case Effect::TEXTURE_TICK:
            durMs = 6;
            break;
        case Effect::TICK:
            durMs = 8;
            break;
        case Effect::CLICK:
            durMs = 12;
            break;
        case Effect::POP:
            durMs = 15;
            break;
        case Effect::THUD:
            durMs = 20;
            break;
        case Effect::HEAVY_CLICK:
            durMs = 22;
            break;
        case Effect::DOUBLE_CLICK:
            durMs = 12;
            isDouble = true;
            break;
        default:
            return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
    }

    uint64_t gen = mGen.fetch_add(1) + 1;
    {
        std::lock_guard<std::mutex> lk(mLock);
        if (!playLocked(durMs, strength)) {
            return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_SERVICE_SPECIFIC));
        }
    }

    int32_t totalMs = isDouble ? (durMs * 2 + 50) : durMs;
    *_aidl_return = totalMs;

    if (isDouble || callback != nullptr) {
        std::thread([this, durMs, strength, isDouble, gen, callback] {
            usleep(static_cast<useconds_t>(durMs) * 1000);
            if (isDouble && mGen.load() == gen) {
                usleep(50 * 1000);
                if (mGen.load() == gen) {
                    std::lock_guard<std::mutex> lk(mLock);
                    playLocked(durMs, strength);
                }
                usleep(static_cast<useconds_t>(durMs) * 1000);
            }
            if (callback != nullptr && mGen.load() == gen) {
                callback->onComplete();
            }
        }).detach();
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::getSupportedEffects(std::vector<Effect>* _aidl_return) {
    *_aidl_return = {Effect::CLICK, Effect::DOUBLE_CLICK, Effect::TICK,
                     Effect::THUD,  Effect::POP,          Effect::HEAVY_CLICK,
                     Effect::TEXTURE_TICK};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::setAmplitude(float amplitude) {
    if (amplitude <= 0.0f || amplitude > 1.0f) {
        return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_ILLEGAL_ARGUMENT));
    }
    std::lock_guard<std::mutex> lk(mLock);
    mAmplitude = amplitude;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::setExternalControl(bool enabled __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getCompositionDelayMax(int32_t* maxDelayMs __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getCompositionSizeMax(int32_t* maxSize __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getSupportedPrimitives(
        std::vector<CompositePrimitive>* supported __unused) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::getPrimitiveDuration(CompositePrimitive primitive __unused,
                                                  int32_t* durationMs __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::compose(const std::vector<CompositeEffect>& composite __unused,
                                     const std::shared_ptr<IVibratorCallback>& callback __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getSupportedAlwaysOnEffects(std::vector<Effect>* _aidl_return __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::alwaysOnEnable(int32_t id __unused, Effect effect __unused,
                                            EffectStrength strength __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::alwaysOnDisable(int32_t id __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getResonantFrequency(float* resonantFreqHz __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getQFactor(float* qFactor __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getFrequencyResolution(float* freqResolutionHz __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getFrequencyMinimum(float* freqMinimumHz __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getBandwidthAmplitudeMap(std::vector<float>* _aidl_return __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getPwlePrimitiveDurationMax(int32_t* durationMs __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getPwleCompositionSizeMax(int32_t* maxSize __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::getSupportedBraking(std::vector<Braking>* supported __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

ndk::ScopedAStatus Vibrator::composePwle(const std::vector<PrimitivePwle>& composite __unused,
                                         const std::shared_ptr<IVibratorCallback>& callback __unused) {
    return ndk::ScopedAStatus(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
}

}  // namespace vibrator
}  // namespace hardware
}  // namespace android
}  // namespace aidl
