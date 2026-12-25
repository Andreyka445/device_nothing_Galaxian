#pragma once

#include <android-base/unique_fd.h>
#include <cutils/properties.h>
#include <system/camera_metadata.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/media.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <log/log.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace galaxian {

struct SensorInfo {
    const char* id;            // "0", "1", "2", "3"
    const char* namePrefix;    // "s5kgn9", "gc16b3", "gc08a3", "gc02m1"
    uint32_t width;
    uint32_t height;
    uint32_t fourcc;           // V4L2_PIX_FMT_SGRBG8 / SRGGB8
    uint8_t facing;            // ANDROID_LENS_FACING_BACK / FRONT
    int32_t orientation;       // 90 / 270
    uint32_t fps;
    float focalLength;
    float physW;
    float physH;
    uint32_t debayerFourcc;
    int flipMask;  // bit0=vflip, bit1=hflip
};

static constexpr SensorInfo kSensors[] = {
    {"0", "s5kgn9", 4080, 3072, V4L2_PIX_FMT_SGRBG8, ANDROID_LENS_FACING_BACK, 90, 30, 5.43f, 8.16f, 6.14f, V4L2_PIX_FMT_SGBRG8, 0},
    {"1", "gc16b3", 2320, 1744, V4L2_PIX_FMT_SRGGB8, ANDROID_LENS_FACING_FRONT, 270, 30, 3.50f, 4.64f, 3.49f, V4L2_PIX_FMT_SRGGB8, 1},
    {"2", "gc08a3", 3264, 2448, V4L2_PIX_FMT_SRGGB8, ANDROID_LENS_FACING_BACK, 90, 30, 1.66f, 3.66f, 2.74f, V4L2_PIX_FMT_SRGGB8, 0},
    {"3", "gc02m1", 1600, 1200, V4L2_PIX_FMT_SRGGB8, ANDROID_LENS_FACING_BACK, 90, 30, 1.77f, 2.80f, 2.10f, V4L2_PIX_FMT_SRGGB8, 0},
};

inline const SensorInfo* findSensorById(const std::string& id) {
    for (const auto& s : kSensors) {
        if (id == s.id) return &s;
    }
    return &kSensors[0];
}

inline bool isBayer8Fourcc(uint32_t fourcc) {
    return fourcc == V4L2_PIX_FMT_SRGGB8 || fourcc == V4L2_PIX_FMT_SGRBG8 ||
           fourcc == V4L2_PIX_FMT_SGBRG8 || fourcc == V4L2_PIX_FMT_SBGGR8;
}

inline std::string findDevNodeByMajorMinor(uint32_t maj, uint32_t min) {
    DIR* dir = opendir("/dev");
    if (!dir) return {};
    std::string result;
    struct dirent* de;
    while ((de = readdir(dir)) != nullptr) {
        if (strncmp(de->d_name, "v4l-subdev", 10) != 0) continue;
        std::string path = std::string("/dev/") + de->d_name;
        struct stat st {};
        if (stat(path.c_str(), &st) == 0 && S_ISCHR(st.st_mode)) {
            if (major(st.st_rdev) == maj && minor(st.st_rdev) == min) {
                result = path;
                break;
            }
        }
    }
    closedir(dir);
    return result;
}

// Routes selected sensor -> mtk-seninf via /dev/media0 and returns sensor subdev fd (or -1)
inline android::base::unique_fd activateSensor(const SensorInfo& sensor) {
    android::base::unique_fd mfd(open("/dev/media0", O_RDWR));
    if (mfd.get() < 0) {
        ALOGE("GalaxianCamera: open /dev/media0 failed: %s", strerror(errno));
        return android::base::unique_fd(-1);
    }

    struct EntityInfo {
        uint32_t id;
        std::string name;
        uint32_t type;
        uint16_t pads;
        uint16_t links;
        uint32_t maj;
        uint32_t min;
    };

    std::vector<EntityInfo> entities;
    struct media_entity_desc edesc {};
    for (uint32_t nextId = MEDIA_ENT_ID_FLAG_NEXT; ;) {
        memset(&edesc, 0, sizeof(edesc));
        edesc.id = nextId;
        if (ioctl(mfd.get(), MEDIA_IOC_ENUM_ENTITIES, &edesc) < 0) break;
        EntityInfo ei;
        ei.id = edesc.id;
        ei.name = edesc.name;
        ei.type = edesc.type;
        ei.pads = edesc.pads;
        ei.links = edesc.links;
        ei.maj = edesc.dev.major;
        ei.min = edesc.dev.minor;
        entities.push_back(ei);
        nextId = edesc.id | MEDIA_ENT_ID_FLAG_NEXT;
    }

    uint32_t targetEntityId = 0;
    uint32_t targetMaj = 0, targetMin = 0;
    for (const auto& e : entities) {
        if (e.name.rfind(sensor.namePrefix, 0) == 0) {
            targetEntityId = e.id;
            targetMaj = e.maj;
            targetMin = e.min;
            break;
        }
    }

    if (targetEntityId == 0) {
        ALOGW("GalaxianCamera: sensor entity %s not found in /dev/media0", sensor.namePrefix);
        return android::base::unique_fd(-1);
    }

    // Disable all other sensor links, enable target sensor link
    for (const auto& e : entities) {
        if (e.links == 0) continue;
        bool isKnownSensor = false;
        for (const auto& ks : kSensors) {
            if (e.name.rfind(ks.namePrefix, 0) == 0) {
                isKnownSensor = true;
                break;
            }
        }
        if (!isKnownSensor) continue;

        std::vector<struct media_pad_desc> pads(e.pads);
        std::vector<struct media_link_desc> links(e.links);
        struct media_links_enum lenum {};
        lenum.entity = e.id;
        lenum.pads = pads.data();
        lenum.links = links.data();
        if (ioctl(mfd.get(), MEDIA_IOC_ENUM_LINKS, &lenum) < 0) continue;

        for (auto& l : links) {
            if (l.flags & MEDIA_LNK_FL_IMMUTABLE) continue;
            bool want = (e.id == targetEntityId);
            bool cur = (l.flags & MEDIA_LNK_FL_ENABLED) != 0;
            if (want != cur) {
                if (want)
                    l.flags |= MEDIA_LNK_FL_ENABLED;
                else
                    l.flags &= ~MEDIA_LNK_FL_ENABLED;
                if (ioctl(mfd.get(), MEDIA_IOC_SETUP_LINK, &l) < 0) {
                    ALOGW("GalaxianCamera: MEDIA_IOC_SETUP_LINK (%s -> %d) failed: %s",
                          e.name.c_str(), want, strerror(errno));
                } else {
                    ALOGI("GalaxianCamera: link %s %s", e.name.c_str(),
                          want ? "ENABLED" : "DISABLED");
                }
            }
        }
    }

    std::string subdevPath = findDevNodeByMajorMinor(targetMaj, targetMin);
    if (subdevPath.empty()) return android::base::unique_fd(-1);

    android::base::unique_fd sfd(open(subdevPath.c_str(), O_RDWR));
    if (sfd.get() >= 0) {
        struct v4l2_subdev_format sfmt {};
        sfmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        sfmt.pad = 0;
        if (ioctl(sfd.get(), VIDIOC_SUBDEV_G_FMT, &sfmt) == 0) {
            sfmt.format.width = sensor.width;
            sfmt.format.height = sensor.height;
            ioctl(sfd.get(), VIDIOC_SUBDEV_S_FMT, &sfmt);
        }
    }
    return sfd;
}

inline bool setTorchBrightness(int level) {
    static const char* kPaths[] = {
        "/sys/class/leds/white:flash/brightness",
        "/sys/class/leds/flash/brightness",
    };
    char buf[16];
    int len = snprintf(buf, sizeof(buf), "%d\n", std::clamp(level, 0, 127));
    for (const char* path : kPaths) {
        int fd = open(path, O_WRONLY);
        if (fd >= 0) {
            ssize_t n = write(fd, buf, len);
            close(fd);
            if (n > 0) return true;
        }
    }
    ALOGW("GalaxianCamera: setTorchBrightness(%d) failed: %s", level, strerror(errno));
    return false;
}

struct AutoExposureState {
    int frameCount = 0;
    int32_t expMin = 4, expMax = 2000, expCur = 500;
    int32_t gainMin = 64, gainMax = 1024, gainCur = 128;
    int32_t evComp = 0;
    bool initialized = false;
    float gainR = 1.0f, gainG = 1.0f, gainB = 1.0f;
    uint32_t cachedFourcc = 0;
    int cachedFlip = -1;

    void initFromSubdev(int sfd) {
        if (sfd < 0 || initialized) return;
        struct v4l2_queryctrl qc {};
        qc.id = V4L2_CID_EXPOSURE;
        if (ioctl(sfd, VIDIOC_QUERYCTRL, &qc) == 0) {
            expMin = qc.minimum;
            expMax = qc.maximum;
            expCur = expMax;
        }
        memset(&qc, 0, sizeof(qc));
        qc.id = V4L2_CID_ANALOGUE_GAIN;
        if (ioctl(sfd, VIDIOC_QUERYCTRL, &qc) == 0) {
            gainMin = qc.minimum;
            gainMax = qc.maximum;
            gainCur = std::clamp(gainMin * 4, gainMin, gainMax);
        }
        apply(sfd);
        initialized = true;
    }

    void apply(int sfd) {
        if (sfd < 0) return;
        struct v4l2_control ctrl {};
        ctrl.id = V4L2_CID_EXPOSURE;
        ctrl.value = expCur;
        ioctl(sfd, VIDIOC_S_CTRL, &ctrl);
        ctrl.id = V4L2_CID_ANALOGUE_GAIN;
        ctrl.value = gainCur;
        ioctl(sfd, VIDIOC_S_CTRL, &ctrl);
    }

    void update(int sfd, float avgY, float avgR, float avgG, float avgB) {
        frameCount++;
        if (avgR > 4.0f && avgG > 4.0f && avgB > 4.0f) {
            float targetR = std::clamp(avgG / avgR, 0.7f, 2.2f);
            float targetB = std::clamp(avgG / avgB, 0.7f, 2.2f);
            float alpha = (frameCount <= 10) ? 0.45f : 0.15f;
            gainR = gainR * (1.0f - alpha) + targetR * alpha;
            gainB = gainB * (1.0f - alpha) + targetB * alpha;
        }
        if (sfd < 0) return;
        if (!initialized) {
            initFromSubdev(sfd);
            return;
        }
        if ((frameCount % 2) != 0) return;
        // Base target linear pre-gamma luma ~58, scaled by EV compensation (1/3 EV per step)
        float targetY = std::clamp(58.0f * std::pow(2.0f, evComp / 3.0f), 10.0f, 180.0f);
        if (avgY < targetY * 0.85f || avgY > targetY * 1.15f) {
            float ratio = targetY / std::max(avgY, 2.0f);
            float factor = std::clamp(std::pow(ratio, 0.7f), 0.35f, 3.0f);
            double total = static_cast<double>(expCur) * static_cast<double>(gainCur);
            double newTotal = total * static_cast<double>(factor);
            int32_t newExp = expCur;
            int32_t newGain = gainCur;
            double maxExpAtMinGain = static_cast<double>(expMax) * static_cast<double>(gainMin);
            if (newTotal <= maxExpAtMinGain) {
                newGain = gainMin;
                newExp = std::clamp(static_cast<int32_t>(newTotal / gainMin + 0.5), expMin, expMax);
            } else {
                newExp = expMax;
                newGain = std::clamp(static_cast<int32_t>(newTotal / expMax + 0.5), gainMin, gainMax);
            }
            if (newExp != expCur || newGain != gainCur) {
                expCur = newExp;
                gainCur = newGain;
                apply(sfd);
            }
        }
    }
};

inline const uint8_t* getSrgbGammaLut() {
    static uint8_t lut[256];
    static bool ready = false;
    if (!ready) {
        for (int i = 0; i < 256; i++) {
            float v = i / 255.0f;
            float g = std::pow(v, 1.0f / 2.2f);
            int iv = static_cast<int>(g * 255.0f + 0.5f);
            lut[i] = static_cast<uint8_t>(std::clamp(iv, 0, 255));
        }
        ready = true;
    }
    return lut;
}

// Fast 4-threaded LUT 2x2 Bayer8 -> I420 debayer with optional 2x downscale, flip, BLC + AWB + sRGB
inline int bayer8ToI420(const uint8_t* src, size_t srcSize, uint32_t fourcc,
                        uint32_t width, uint32_t height,
                        uint8_t* dstY, int yStride,
                        uint8_t* dstU, int uStride,
                        uint8_t* dstV, int vStride,
                        int subdevFd, AutoExposureState& ae,
                        int flipMask = 0, int scaleDiv = 1, const char* camId = "0") {
    if (!src || srcSize < static_cast<size_t>(width) * height) return -1;
    if (scaleDiv != 1 && scaleDiv != 2) scaleDiv = 1;

    // Live override via debug.galaxian.cam.bayer.<id> and debug.galaxian.cam.flip.<id> (checked every 15 frames)
    if (ae.cachedFlip < 0 || (ae.frameCount % 15) == 0) {
        ae.cachedFourcc = fourcc;
        ae.cachedFlip = flipMask;
        char propKey[64], propVal[PROPERTY_VALUE_MAX];
        snprintf(propKey, sizeof(propKey), "debug.galaxian.cam.bayer.%s", camId ? camId : "0");
        if (property_get(propKey, propVal, "") > 0) {
            if (strcmp(propVal, "RGGB") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SRGGB8;
            else if (strcmp(propVal, "GRBG") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SGRBG8;
            else if (strcmp(propVal, "GBRG") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SGBRG8;
            else if (strcmp(propVal, "BGGR") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SBGGR8;
        }
        snprintf(propKey, sizeof(propKey), "debug.galaxian.cam.flip.%s", camId ? camId : "0");
        if (property_get(propKey, propVal, "") > 0) {
            ae.cachedFlip = atoi(propVal) & 3;
        }
    }
    fourcc = ae.cachedFourcc;
    flipMask = ae.cachedFlip;
    const bool vflip = (flipMask & 1) != 0;
    const bool hflip = (flipMask & 2) != 0;

    const uint8_t* gamma = getSrgbGammaLut();
    const int gR = static_cast<int>(ae.gainR * 256.0f);
    const int gB = static_cast<int>(ae.gainB * 256.0f);

    uint8_t lutR[256], lutG[256], lutB[256];
    for (int i = 0; i < 256; i++) {
        int blc = (i > 16) ? std::min(255, ((i - 16) * 273) >> 8) : 0;
        lutR[i] = gamma[std::min(255, (blc * gR) >> 8)];
        lutG[i] = gamma[blc];
        lutB[i] = gamma[std::min(255, (blc * gB) >> 8)];
    }

    int idxR = 0, idxG0 = 1, idxG1 = 2, idxB = 3;
    switch (fourcc) {
        case V4L2_PIX_FMT_SGRBG8:
            idxG0 = 0; idxR = 1; idxB = 2; idxG1 = 3;
            break;
        case V4L2_PIX_FMT_SGBRG8:
            idxG0 = 0; idxB = 1; idxR = 2; idxG1 = 3;
            break;
        case V4L2_PIX_FMT_SBGGR8:
            idxB = 0; idxG0 = 1; idxG1 = 2; idxR = 3;
            break;
        case V4L2_PIX_FMT_SRGGB8:
        default:
            idxR = 0; idxG0 = 1; idxG1 = 2; idxB = 3;
            break;
    }

    const uint32_t outW = (scaleDiv == 2) ? ((width / 2) & ~3u) : (width & ~1u);
    const uint32_t outH = (scaleDiv == 2) ? ((height / 2) & ~3u) : (height & ~1u);
    const uint32_t halfOutW = outW >> 1;
    const uint32_t halfOutH = outH >> 1;
    const uint32_t step = static_cast<uint32_t>(2 * scaleDiv);
    const uint32_t srcHLimit = outH * static_cast<uint32_t>(scaleDiv);
    const uint32_t srcWLimit = outW * static_cast<uint32_t>(scaleDiv);
    const int kThreads = 4;
    uint64_t sumR[kThreads] = {}, sumG[kThreads] = {}, sumB[kThreads] = {}, cnt[kThreads] = {};

    auto worker = [&](int tid, uint32_t oyStart, uint32_t oyEnd) {
        uint64_t sR = 0, sG = 0, sB = 0, c = 0;
        const int rOff = (idxR & 1) + ((idxR >> 1) ? static_cast<int>(width) : 0);
        const int g0Off = (idxG0 & 1) + ((idxG0 >> 1) ? static_cast<int>(width) : 0);
        const int g1Off = (idxG1 & 1) + ((idxG1 >> 1) ? static_cast<int>(width) : 0);
        const int bOff = (idxB & 1) + ((idxB >> 1) ? static_cast<int>(width) : 0);

        for (uint32_t oy = oyStart; oy < oyEnd; oy += 2) {
            uint32_t sy = oy * static_cast<uint32_t>(scaleDiv);
            if (sy + 1 >= srcHLimit) break;
            const uint8_t* row = src + sy * width;
            uint32_t outY = vflip ? (outH - 2 - oy) : oy;
            uint32_t outUV = vflip ? (halfOutH - 1 - (oy >> 1)) : (oy >> 1);
            uint16_t* y0 = reinterpret_cast<uint16_t*>(dstY + outY * yStride);
            uint16_t* y1 = reinterpret_cast<uint16_t*>(dstY + (outY + 1) * yStride);
            uint8_t* uRow = dstU + outUV * uStride;
            uint8_t* vRow = dstV + outUV * vStride;
            const bool sampleRow = ((oy & 14) == 0);

            uint32_t ox = 0;
            for (uint32_t sx = 0; sx + 1 < srcWLimit && ox < halfOutW; sx += step, ox++) {
                const uint8_t* p = row + sx;
                int rawR = p[rOff];
                int rawG = (p[g0Off] + p[g1Off]) >> 1;
                int rawB = p[bOff];

                if (sampleRow && ((ox & 7) == 0)) {
                    sR += (rawR > 16) ? (rawR - 16) : 0;
                    sG += (rawG > 16) ? (rawG - 16) : 0;
                    sB += (rawB > 16) ? (rawB - 16) : 0;
                    c++;
                }

                int rG = lutR[rawR];
                int gG = lutG[rawG];
                int bG = lutB[rawB];

                int Y = ((66 * rG + 129 * gG + 25 * bG + 128) >> 8) + 16;
                // 1.35x chroma boost (zero-sum neutral gray preserving)
                int U = ((-51 * rG - 100 * gG + 151 * bG + 128) >> 8) + 128;
                int V = ((151 * rG - 127 * gG - 24 * bG + 128) >> 8) + 128;

                uint8_t yv = static_cast<uint8_t>(Y < 16 ? 16 : (Y > 235 ? 235 : Y));
                uint16_t yy = static_cast<uint16_t>(yv) | (static_cast<uint16_t>(yv) << 8);
                uint32_t outX = hflip ? (halfOutW - 1 - ox) : ox;
                y0[outX] = yy;
                y1[outX] = yy;
                uRow[outX] = static_cast<uint8_t>(U < 16 ? 16 : (U > 240 ? 240 : U));
                vRow[outX] = static_cast<uint8_t>(V < 16 ? 16 : (V > 240 ? 240 : V));
            }
        }
        sumR[tid] = sR;
        sumG[tid] = sG;
        sumB[tid] = sB;
        cnt[tid] = c;
    };

    uint32_t stripe = ((outH / kThreads) & ~1u);
    std::thread threads[kThreads - 1];
    for (int t = 0; t < kThreads - 1; t++) {
        threads[t] = std::thread(worker, t, t * stripe, (t + 1) * stripe);
    }
    worker(kThreads - 1, (kThreads - 1) * stripe, outH);
    for (int t = 0; t < kThreads - 1; t++) {
        threads[t].join();
    }

    uint64_t totR = 0, totG = 0, totB = 0, totC = 0;
    for (int t = 0; t < kThreads; t++) {
        totR += sumR[t];
        totG += sumG[t];
        totB += sumB[t];
        totC += cnt[t];
    }
    if (totC > 0) {
        ae.update(subdevFd, static_cast<float>(totG) / totC,
                  static_cast<float>(totR) / totC,
                  static_cast<float>(totG) / totC,
                  static_cast<float>(totB) / totC);
    }
    return 0;
}

}  // namespace galaxian
