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
    {"2", "gc08a3", 3264, 2448, V4L2_PIX_FMT_SRGGB8, ANDROID_LENS_FACING_BACK, 90, 30, 1.66f, 3.66f, 2.74f, V4L2_PIX_FMT_SRGGB8, 2},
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
            gainMax = (qc.maximum == 1024 && qc.minimum == 64) ? 512 : qc.maximum;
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

inline android::base::unique_fd openLensSubdev(const char* namePrefix) {
    android::base::unique_fd mfd(open("/dev/media0", O_RDWR));
    if (mfd.get() < 0) return android::base::unique_fd(-1);
    struct media_entity_desc edesc {};
    for (uint32_t nextId = MEDIA_ENT_ID_FLAG_NEXT; ;) {
        memset(&edesc, 0, sizeof(edesc));
        edesc.id = nextId;
        if (ioctl(mfd.get(), MEDIA_IOC_ENUM_ENTITIES, &edesc) < 0) break;
        if (strncmp(edesc.name, namePrefix, strlen(namePrefix)) == 0) {
            std::string devNode = findDevNodeByMajorMinor(edesc.dev.major, edesc.dev.minor);
            if (!devNode.empty()) {
                int lfd = open(devNode.c_str(), O_RDWR);
                if (lfd >= 0) {
                    ALOGI("GalaxianCamera: opened lens %s (%s)", edesc.name, devNode.c_str());
                    return android::base::unique_fd(lfd);
                }
            }
            break;
        }
        nextId = edesc.id | MEDIA_ENT_ID_FLAG_NEXT;
    }
    return android::base::unique_fd(-1);
}

struct AutoFocusState {
    enum Phase { SEEK_START, COARSE, SEEK_FINE, FINE, SEEK_BEST, LOCKED };
    Phase phase = SEEK_START;
    int32_t curPos = 420;
    int32_t bestPos = 420;
    float bestScore = 0.0f;
    float lockedScore = 0.0f;
    int32_t fineMin = 300;
    int32_t fineMax = 600;
    int settleFrames = 0;
    int defocusCount = 0;
    int frameCount = 0;
    int32_t manualPos = -1;
    float roiX0 = 0.25f, roiY0 = 0.25f, roiX1 = 0.75f, roiY1 = 0.75f;
    int32_t lastRoi[4] = {0, 0, 0, 0};

    static void setPosRaw(int lfd, int32_t pos) {
        if (lfd < 0) return;
        struct v4l2_control ctrl {};
        ctrl.id = V4L2_CID_FOCUS_ABSOLUTE;
        ctrl.value = std::clamp(pos, 0, 1023);
        ioctl(lfd, VIDIOC_S_CTRL, &ctrl);
    }

    bool stepToward(int lfd, int32_t dst, int32_t maxStep = 24) {
        dst = std::clamp(dst, 120, 860);
        int32_t diff = dst - curPos;
        if (diff > maxStep) curPos += maxStep;
        else if (diff < -maxStep) curPos -= maxStep;
        else curPos = dst;
        setPosRaw(lfd, curPos);
        return curPos == dst;
    }

    bool setRegion(const int32_t* reg, uint32_t activeW, uint32_t activeH) {
        if (!reg || activeW == 0 || activeH == 0) return false;
        int32_t x0 = reg[0], y0 = reg[1], x1 = reg[2], y1 = reg[3], w = reg[4];
        if (w <= 0 || x1 <= x0 || y1 <= y0) return false;
        bool changed = (x0 != lastRoi[0] || y0 != lastRoi[1] || x1 != lastRoi[2] || y1 != lastRoi[3]);
        if (changed) {
            lastRoi[0] = x0; lastRoi[1] = y0; lastRoi[2] = x1; lastRoi[3] = y1;
            roiX0 = std::clamp(static_cast<float>(x0) / activeW, 0.05f, 0.85f);
            roiY0 = std::clamp(static_cast<float>(y0) / activeH, 0.05f, 0.85f);
            roiX1 = std::clamp(static_cast<float>(x1) / activeW, roiX0 + 0.10f, 0.95f);
            roiY1 = std::clamp(static_cast<float>(y1) / activeH, roiY0 + 0.10f, 0.95f);
        }
        return changed;
    }

    void restart(int lfd) {
        phase = SEEK_START;
        bestPos = curPos;
        bestScore = 0.0f;
        settleFrames = 0;
        defocusCount = 0;
        stepToward(lfd, 200, 28);
    }

    void update(int lfd, float score, bool trigger) {
        if (lfd < 0) return;
        frameCount++;
        if (frameCount == 1 || (frameCount % 15) == 0) {
            char propVal[PROPERTY_VALUE_MAX];
            if (property_get("debug.galaxian.cam.af", propVal, "") > 0 && propVal[0] != '\0') {
                int v = atoi(propVal);
                if (v >= 0 && v <= 1023) {
                    if (manualPos != v) {
                        manualPos = v;
                        stepToward(lfd, v, 32);
                    }
                    return;
                }
            } else {
                manualPos = -1;
            }
        }
        if (manualPos >= 0) return;

        if (frameCount == 1) {
            curPos = 420;
            setPosRaw(lfd, curPos);
            restart(lfd);
            return;
        }
        if (trigger) {
            restart(lfd);
            return;
        }
        if (phase == SEEK_START) {
            if (stepToward(lfd, 200, 28)) {
                phase = COARSE;
                bestScore = 0.0f;
                bestPos = 200;
                settleFrames = 1;
            }
            return;
        }
        if (phase == SEEK_FINE) {
            if (stepToward(lfd, fineMin, 28)) {
                phase = FINE;
                bestScore = 0.0f;
                bestPos = fineMin;
                settleFrames = 1;
            }
            return;
        }
        if (phase == SEEK_BEST) {
            if (stepToward(lfd, bestPos, 24)) {
                phase = LOCKED;
                lockedScore = bestScore;
                defocusCount = 0;
                ALOGI("GalaxianCamera: CDAF locked at pos=%d score=%.2f", bestPos, lockedScore);
            }
            return;
        }
        if (settleFrames > 0) {
            settleFrames--;
            return;
        }
        if (phase == COARSE) {
            if (score > bestScore) {
                bestScore = score;
                bestPos = curPos;
            }
            if (curPos + 28 <= 760) {
                stepToward(lfd, curPos + 28, 28);
                settleFrames = 1;
            } else {
                fineMin = std::max(140, bestPos - 48);
                fineMax = std::min(820, bestPos + 48);
                phase = SEEK_FINE;
                stepToward(lfd, fineMin, 28);
            }
        } else if (phase == FINE) {
            if (score > bestScore) {
                bestScore = score;
                bestPos = curPos;
            }
            if (curPos + 10 <= fineMax) {
                stepToward(lfd, curPos + 10, 10);
                settleFrames = 1;
            } else {
                phase = SEEK_BEST;
                stepToward(lfd, bestPos, 24);
            }
        } else {
            // LOCKED: hold firmly, only rescan on dramatic scene change
            if (lockedScore > 2.0f && score < lockedScore * 0.40f) {
                if (++defocusCount >= 30) {
                    restart(lfd);
                }
            } else {
                defocusCount = 0;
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
                        uint8_t* dstY, uint32_t yStride,
                        uint8_t* dstU, uint32_t uStride,
                        uint8_t* dstV, uint32_t vStride,
                        int subdevFd, AutoExposureState& ae,
                        int flipMask = 0, int scaleDiv = 1, const char* camId = "0",
                        int lensFd = -1, AutoFocusState* af = nullptr,
                        bool afTrigger = false, float roiZoom = 1.0f) {
    if (srcSize < static_cast<size_t>(width) * height || width < 8 || height < 8) return -1;
    if (scaleDiv != 1 && scaleDiv != 2) scaleDiv = 1;

    // Live override via debug.galaxian.cam.bayer.<id> and debug.galaxian.cam.flip.<id> (checked every 15 frames)
    if (ae.cachedFlip < 0 || (ae.frameCount % 15) == 0) {
        ae.cachedFourcc = fourcc;
        ae.cachedFlip = flipMask;
        char propKey[64], propVal[PROPERTY_VALUE_MAX];
        snprintf(propKey, sizeof(propKey), "debug.galaxian.cam.bayer.%s", camId ? camId : "0");
        if (property_get(propKey, propVal, "") > 0) {
            if (strcasecmp(propVal, "RGGB") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SRGGB8;
            else if (strcasecmp(propVal, "GRBG") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SGRBG8;
            else if (strcasecmp(propVal, "GBRG") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SGBRG8;
            else if (strcasecmp(propVal, "BGGR") == 0) ae.cachedFourcc = V4L2_PIX_FMT_SBGGR8;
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

    // Stock ISP_param.db (fwccm D65) 3x3 CCM blended with identity (Q8, each row sums to 256)
    struct CcmQ8 { int c[9]; };
    static constexpr CcmQ8 kCcmTable[4] = {
        // 0: s5kgn9sp (65% stock D65 CCM)
        {{ 394, -110,  -28,  -23,  332,  -53,    1, -133,  388}},
        // 1: gc16b3c (65% stock D65 CCM)
        {{ 376, -108,  -12,  -30,  351,  -65,    1, -127,  382}},
        // 2: gc08a3/gc08a8 (55% stock D65 CCM)
        {{ 406, -120,  -30,  -30,  330,  -44,    8, -197,  445}},
        // 3: gc02m1 (65% stock D65 CCM)
        {{ 339,  -40,  -43,  -47,  400,  -97,  -23,  -68,  347}},
    };
    int camIdx = (camId && camId[0] >= '0' && camId[0] <= '3') ? (camId[0] - '0') : 0;
    const int* ccm = kCcmTable[camIdx].c;

    const uint8_t* gamma = getSrgbGammaLut();
    const int gR = static_cast<int>(ae.gainR * 256.0f);
    const int gB = static_cast<int>(ae.gainB * 256.0f);

    // Linear BLC + AWB LUT (pre-CCM, pre-gamma)
    uint8_t linR[256], linG[256], linB[256];
    for (int i = 0; i < 256; i++) {
        int blc = (i > 16) ? std::min(255, ((i - 16) * 273) >> 8) : 0;
        linR[i] = static_cast<uint8_t>(std::min(255, (blc * gR) >> 8));
        linG[i] = static_cast<uint8_t>(blc);
        linB[i] = static_cast<uint8_t>(std::min(255, (blc * gB) >> 8));
    }

    // Bayer pattern positions in 2x2 block: (row, col)
    // row 0: (0,0)=pos0, (0,1)=pos1; row 1: (1,0)=pos2, (1,1)=pos3
    int rRow = 0, rCol = 0, bRow = 1, bCol = 1;
    int g0Row = 0, g0Col = 1, g1Row = 1, g1Col = 0;
    switch (fourcc) {
        case V4L2_PIX_FMT_SGRBG8:
            g0Row = 0; g0Col = 0; rRow = 0; rCol = 1;
            bRow = 1; bCol = 0; g1Row = 1; g1Col = 1;
            break;
        case V4L2_PIX_FMT_SGBRG8:
            g0Row = 0; g0Col = 0; bRow = 0; bCol = 1;
            rRow = 1; rCol = 0; g1Row = 1; g1Col = 1;
            break;
        case V4L2_PIX_FMT_SBGGR8:
            bRow = 0; bCol = 0; g0Row = 0; g0Col = 1;
            g1Row = 1; g1Col = 0; rRow = 1; rCol = 1;
            break;
        case V4L2_PIX_FMT_SRGGB8:
        default:
            rRow = 0; rCol = 0; g0Row = 0; g0Col = 1;
            g1Row = 1; g1Col = 0; bRow = 1; bCol = 1;
            break;
    }

    const uint32_t outW = (scaleDiv == 2) ? ((width / 2) & ~3u) : (width & ~1u);
    const uint32_t outH = (scaleDiv == 2) ? ((height / 2) & ~3u) : (height & ~1u);
    const uint32_t halfOutW = outW >> 1;
    const uint32_t halfOutH = outH >> 1;
    const uint32_t step = static_cast<uint32_t>(2 * scaleDiv);

    // Optional zoom ROI (only debayer visible center window when zooming at scaleDiv==1)
    uint32_t oyMin = 0, oyMax = outH;
    uint32_t oxMin = 0, oxMax = halfOutW;
    if (scaleDiv == 1 && roiZoom > 1.25f) {
        uint32_t visW = std::min(outW, static_cast<uint32_t>(outW / roiZoom) + 96u);
        uint32_t visH = std::min(outH, static_cast<uint32_t>(outH / roiZoom) + 96u);
        uint32_t y0 = ((outH - visH) / 2) & ~1u;
        uint32_t y1 = std::min(outH, (y0 + visH + 1u) & ~1u);
        uint32_t x0 = ((outW - visW) / 2) & ~1u;
        uint32_t x1 = std::min(outW, (x0 + visW + 1u) & ~1u);
        oyMin = y0;
        oyMax = y1;
        oxMin = x0 >> 1;
        oxMax = (x1 + 1u) >> 1;
    }

    const int kThreads = 4;
    uint64_t sumR[kThreads] = {}, sumG[kThreads] = {}, sumB[kThreads] = {}, cnt[kThreads] = {};
    uint64_t focusSum[kThreads] = {}, focusCnt[kThreads] = {};
    const bool isMacro = (camIdx == 3);
    const bool doImpulse = (isMacro || (ae.gainMin > 0 && ae.gainCur > ae.gainMin * 3));
    const bool calcFocus = (lensFd >= 0 && af != nullptr);
    const uint32_t afY0 = calcFocus ? std::max(oyMin, static_cast<uint32_t>(outH * af->roiY0)) : (outH >> 2);
    const uint32_t afY1 = calcFocus ? std::min(oyMax, static_cast<uint32_t>(outH * af->roiY1)) : ((outH * 3) >> 2);
    const uint32_t afX0 = calcFocus ? std::max(oxMin, static_cast<uint32_t>(halfOutW * af->roiX0)) : (halfOutW >> 2);
    const uint32_t afX1 = calcFocus ? std::min(oxMax, static_cast<uint32_t>(halfOutW * af->roiX1)) : ((halfOutW * 3) >> 2);

    auto worker = [&](int tid, uint32_t oyStart, uint32_t oyEnd) {
        uint64_t sR = 0, sG = 0, sB = 0, c = 0, fSum = 0, fCnt = 0;

        // L1-cached row copy buffers: linear memcpy from uncached V4L2 DMA is 5-10x faster
        // than random byte reads!
        const uint32_t sxStart = oxMin * step;
        const uint32_t sxEnd = std::min(width, oxMax * step);
        const uint32_t copyX0 = (sxStart >= 2) ? (sxStart - 2) : 0;
        const uint32_t copyX1 = std::min(width, sxEnd + 2);
        const uint32_t copyLen = (copyX1 > copyX0) ? (copyX1 - copyX0) : 0;
        if (copyLen < 4) return;

        std::vector<uint8_t> lPrev(copyLen), lCur0(copyLen), lCur1(copyLen), lNext(copyLen);
        const uint8_t* pPrev = lPrev.data() - copyX0;
        const uint8_t* pCur0 = lCur0.data() - copyX0;
        const uint8_t* pCur1 = lCur1.data() - copyX0;
        const uint8_t* pNext = lNext.data() - copyX0;

        auto clamp255 = [](int v) -> int { return v < 0 ? 0 : (v > 255 ? 255 : v); };
        auto clampY = [](int v) -> uint8_t { return static_cast<uint8_t>(v < 16 ? 16 : (v > 235 ? 235 : v)); };
        auto clampC = [](int v) -> uint8_t { return static_cast<uint8_t>(v < 16 ? 16 : (v > 240 ? 240 : v)); };

        for (uint32_t oy = oyStart; oy < oyEnd; oy += 2) {
            uint32_t sy = oy * static_cast<uint32_t>(scaleDiv);
            if (sy + 1 >= height) break;

            // Linear DMA -> L1 cache memcpy
            std::memcpy(lCur0.data(), src + static_cast<size_t>(sy) * width + copyX0, copyLen);
            std::memcpy(lCur1.data(), src + static_cast<size_t>(sy + 1) * width + copyX0, copyLen);
            if (scaleDiv == 1) {
                uint32_t syPrev = (sy > 0) ? (sy - 1) : (sy + 1);
                uint32_t syNext = (sy + 2 < height) ? (sy + 2) : sy;
                std::memcpy(lPrev.data(), src + static_cast<size_t>(syPrev) * width + copyX0, copyLen);
                std::memcpy(lNext.data(), src + static_cast<size_t>(syNext) * width + copyX0, copyLen);
            }

            uint32_t outY = vflip ? (outH - 2 - oy) : oy;
            uint32_t outUV = vflip ? (halfOutH - 1 - (oy >> 1)) : (oy >> 1);
            uint16_t* y0 = reinterpret_cast<uint16_t*>(dstY + outY * yStride);
            uint16_t* y1 = reinterpret_cast<uint16_t*>(dstY + (outY + 1) * yStride);
            uint8_t* uRow = dstU + outUV * uStride;
            uint8_t* vRow = dstV + outUV * vStride;
            const bool sampleRow = ((oy & 14) == 0);

            const uint8_t* rRowPtr = (rRow == 0) ? pCur0 : pCur1;
            const uint8_t* bRowPtr = (bRow == 0) ? pCur0 : pCur1;
            const uint8_t* g0RowPtr = (g0Row == 0) ? pCur0 : pCur1;
            const uint8_t* g1RowPtr = (g1Row == 0) ? pCur0 : pCur1;
            const uint8_t* rVertNeighbor = (rRow == 0) ? pPrev : pNext;
            const uint8_t* bVertNeighbor = (bRow == 0) ? pPrev : pNext;

            for (uint32_t ox = oxMin; ox < oxMax; ox++) {
                uint32_t sx = ox * step;
                if (sx + 1 >= width) break;

                int rawR, rawB, rawG0, rawG1;
                int gAtR, gAtB;
                if (scaleDiv == 2 && sx + 3 < copyX1) {
                    // 2x horizontal binning in L1 cache (0 extra DMA traffic!)
                    rawR  = (rRowPtr[sx + rCol]   + rRowPtr[sx + rCol + 2]   + 1) >> 1;
                    rawB  = (bRowPtr[sx + bCol]   + bRowPtr[sx + bCol + 2]   + 1) >> 1;
                    rawG0 = (g0RowPtr[sx + g0Col] + g0RowPtr[sx + g0Col + 2] + 1) >> 1;
                    rawG1 = (g1RowPtr[sx + g1Col] + g1RowPtr[sx + g1Col + 2] + 1) >> 1;
                    gAtR = (rawG0 + rawG1) >> 1;
                    gAtB = gAtR;
                } else {
                    rawR  = rRowPtr[sx + rCol];
                    rawB  = bRowPtr[sx + bCol];
                    rawG0 = g0RowPtr[sx + g0Col];
                    rawG1 = g1RowPtr[sx + g1Col];
                    if (doImpulse && sx >= copyX0 + 2 && sx + 3 < copyX1) {
                        int rL = rRowPtr[sx + rCol - 2], rN = rRowPtr[sx + rCol + 2];
                        if (rawR > std::max(rL, rN) + 28) rawR = (rL + rN) >> 1;
                        int bL = bRowPtr[sx + bCol - 2], bN = bRowPtr[sx + bCol + 2];
                        if (rawB > std::max(bL, bN) + 28) rawB = (bL + bN) >> 1;
                    }
                    // True 3x3 bilinear green interpolation at R and B sites (eliminates 2x2 pixelation!)
                    if (scaleDiv == 1 && sx >= copyX0 + 1 && sx + 2 < copyX1) {
                        int rx = static_cast<int>(sx) + rCol;
                        int bx = static_cast<int>(sx) + bCol;
                        int rG_h = rRowPtr[rx - 1] + rRowPtr[rx + 1];
                        int rG_v = rVertNeighbor[rx] + ((rRow == 0) ? pCur1[rx] : pCur0[rx]);
                        gAtR = (rG_h + rG_v + 2) >> 2;
                        int bG_h = bRowPtr[bx - 1] + bRowPtr[bx + 1];
                        int bG_v = bVertNeighbor[bx] + ((bRow == 0) ? pCur1[bx] : pCur0[bx]);
                        gAtB = (bG_h + bG_v + 2) >> 2;
                    } else {
                        gAtR = (rawG0 + rawG1) >> 1;
                        gAtB = gAtR;
                    }
                }

                int rawG = (rawG0 + rawG1) >> 1;
                if (calcFocus && sampleRow && oy >= afY0 && oy < afY1 && ox >= afX0 && ox < afX1 && ox > oxMin) {
                    int prevG = (g0RowPtr[sx - step + g0Col] + g1RowPtr[sx - step + g1Col]) >> 1;
                    int d = rawG - prevG;
                    fSum += static_cast<uint64_t>(d < 0 ? -d : d);
                    fCnt++;
                }

                if (sampleRow && ((ox & 7) == 0)) {
                    sR += (rawR > 16) ? (rawR - 16) : 0;
                    sG += (rawG > 16) ? (rawG - 16) : 0;
                    sB += (rawB > 16) ? (rawB - 16) : 0;
                    c++;
                }

                // Linear BLC + AWB -> Stock 3x3 CCM -> sRGB gamma
                int lr = linR[rawR];
                int lg = linG[rawG];
                int lb = linB[rawB];
                int cr = clamp255((ccm[0] * lr + ccm[1] * lg + ccm[2] * lb + 128) >> 8);
                int cg = clamp255((ccm[3] * lr + ccm[4] * lg + ccm[5] * lb + 128) >> 8);
                int cb = clamp255((ccm[6] * lr + ccm[7] * lg + ccm[8] * lb + 128) >> 8);

                int rG = gamma[cr];
                int gG = gamma[cg];
                int bG = gamma[cb];

                // Per-pixel luma inside 2x2 quad using bilinear green deltas (crisp edges, zero blocks)
                int baseRB = 66 * rG + 25 * bG + 128;
                int g0G = gamma[clamp255(cg + (linG[rawG0] - lg))];
                int g1G = gamma[clamp255(cg + (linG[rawG1] - lg))];
                int gRG = gamma[clamp255(cg + (linG[gAtR]  - lg))];
                int gBG = gamma[clamp255(cg + (linG[gAtB]  - lg))];

                uint8_t yG0 = clampY(((baseRB + 129 * g0G) >> 8) + 16);
                uint8_t yG1 = clampY(((baseRB + 129 * g1G) >> 8) + 16);
                uint8_t yAtR = clampY(((baseRB + 129 * gRG) >> 8) + 16);
                uint8_t yAtB = clampY(((baseRB + 129 * gBG) >> 8) + 16);

                // Place the 4 distinct luma pixels at their true (row, col) positions
                uint8_t p00, p01, p10, p11;
                if (rRow == 0 && rCol == 0) {        // RGGB
                    p00 = yAtR; p01 = yG0; p10 = yG1; p11 = yAtB;
                } else if (rRow == 0 && rCol == 1) { // GRBG
                    p00 = yG0; p01 = yAtR; p10 = yAtB; p11 = yG1;
                } else if (bRow == 0 && bCol == 1) { // GBRG
                    p00 = yG0; p01 = yAtB; p10 = yAtR; p11 = yG1;
                } else {                             // BGGR
                    p00 = yAtB; p01 = yG0; p10 = yG1; p11 = yAtR;
                }

                // Standard BT.601 chroma (no artificial 1.35x noise amplification — stock CCM handles color)
                int U = ((-38 * rG - 74 * gG + 112 * bG + 128) >> 8) + 128;
                int V = ((112 * rG - 94 * gG - 18 * bG + 128) >> 8) + 128;

                uint32_t outX = hflip ? (halfOutW - 1 - ox) : ox;
                y0[outX] = hflip ? (static_cast<uint16_t>(p01) | (static_cast<uint16_t>(p00) << 8))
                                 : (static_cast<uint16_t>(p00) | (static_cast<uint16_t>(p01) << 8));
                y1[outX] = hflip ? (static_cast<uint16_t>(p11) | (static_cast<uint16_t>(p10) << 8))
                                 : (static_cast<uint16_t>(p10) | (static_cast<uint16_t>(p11) << 8));
                uRow[outX] = clampC(U);
                vRow[outX] = clampC(V);
            }
        }
        sumR[tid] = sR;
        sumG[tid] = sG;
        sumB[tid] = sB;
        cnt[tid] = c;
        focusSum[tid] = fSum;
        focusCnt[tid] = fCnt;
    };

    uint32_t span = (oyMax > oyMin) ? (oyMax - oyMin) : 0;
    uint32_t stripe = ((span / kThreads) & ~1u);
    if (stripe < 2) {
        worker(0, oyMin, oyMax);
    } else {
        std::thread threads[kThreads - 1];
        for (int t = 0; t < kThreads - 1; t++) {
            threads[t] = std::thread(worker, t, oyMin + t * stripe, oyMin + (t + 1) * stripe);
        }
        worker(kThreads - 1, oyMin + (kThreads - 1) * stripe, oyMax);
        for (int t = 0; t < kThreads - 1; t++) {
            threads[t].join();
        }
    }

    uint64_t totR = 0, totG = 0, totB = 0, totC = 0;
    for (int t = 0; t < kThreads; t++) {
        totR += sumR[t];
        totG += sumG[t];
        totB += sumB[t];
        totC += cnt[t];
    }
    if (totC > 0) {
        float avgG = static_cast<float>(totG) / totC;
        ae.update(subdevFd, avgG,
                  static_cast<float>(totR) / totC,
                  avgG,
                  static_cast<float>(totB) / totC);
        if (calcFocus) {
            uint64_t totF = 0, totFC = 0;
            for (int t = 0; t < kThreads; t++) {
                totF += focusSum[t];
                totFC += focusCnt[t];
            }
            if (totFC > 0) {
                float normScore = (static_cast<float>(totF) / totFC) * 100.0f / std::max(avgG, 8.0f);
                af->update(lensFd, normScore, afTrigger);
            }
        }
    }
    return 0;
}

}  // namespace galaxian
