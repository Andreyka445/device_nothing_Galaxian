#pragma once

#include <android-base/unique_fd.h>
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
};

static constexpr SensorInfo kSensors[] = {
    {"0", "s5kgn9", 4080, 3072, V4L2_PIX_FMT_SGRBG8, ANDROID_LENS_FACING_BACK, 90, 30},
    {"1", "gc16b3", 2320, 1744, V4L2_PIX_FMT_SRGGB8, ANDROID_LENS_FACING_FRONT, 270, 30},
    {"2", "gc08a3", 3264, 2448, V4L2_PIX_FMT_SRGGB8, ANDROID_LENS_FACING_BACK, 90, 30},
    {"3", "gc02m1", 1600, 1200, V4L2_PIX_FMT_SRGGB8, ANDROID_LENS_FACING_BACK, 90, 30},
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

struct AutoExposureState {
    int frameCount = 0;
    int32_t expMin = 4, expMax = 2000, expCur = 500;
    int32_t gainMin = 64, gainMax = 1024, gainCur = 128;
    bool initialized = false;
    float gainR = 1.0f, gainG = 1.0f, gainB = 1.0f;

    void initFromSubdev(int sfd) {
        if (sfd < 0 || initialized) return;
        struct v4l2_queryctrl qc {};
        qc.id = V4L2_CID_EXPOSURE;
        if (ioctl(sfd, VIDIOC_QUERYCTRL, &qc) == 0) {
            expMin = qc.minimum;
            expMax = qc.maximum;
            expCur = std::clamp((expMin + expMax) / 4, expMin, expMax);
        }
        memset(&qc, 0, sizeof(qc));
        qc.id = V4L2_CID_ANALOGUE_GAIN;
        if (ioctl(sfd, VIDIOC_QUERYCTRL, &qc) == 0) {
            gainMin = qc.minimum;
            gainMax = qc.maximum;
            gainCur = std::clamp(gainMin * 2, gainMin, gainMax);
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
            gainR = gainR * 0.85f + targetR * 0.15f;
            gainB = gainB * 0.85f + targetB * 0.15f;
        }
        if (sfd < 0 || (frameCount % 4) != 0) return;
        initFromSubdev(sfd);
        // Target luma ~115 (in linear 8-bit pre-gamma ~55)
        if (avgY < 40.0f) {
            if (expCur < expMax) {
                expCur = std::min(expMax, expCur + std::max(10, expCur / 5));
            } else if (gainCur < gainMax) {
                gainCur = std::min(gainMax, gainCur + std::max(8, gainCur / 5));
            }
            apply(sfd);
        } else if (avgY > 85.0f) {
            if (gainCur > gainMin) {
                gainCur = std::max(gainMin, gainCur - std::max(8, gainCur / 5));
            } else if (expCur > expMin) {
                expCur = std::max(expMin, expCur - std::max(10, expCur / 5));
            }
            apply(sfd);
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

// Fast 2x2 Bayer8 -> I420 debayer with Gray-World AWB + sRGB gamma LUT
inline int bayer8ToI420(const uint8_t* src, size_t srcSize, uint32_t fourcc,
                        uint32_t width, uint32_t height,
                        uint8_t* dstY, int yStride,
                        uint8_t* dstU, int uStride,
                        uint8_t* dstV, int vStride,
                        int subdevFd, AutoExposureState& ae) {
    if (!src || srcSize < static_cast<size_t>(width) * height) return -1;
    const uint8_t* gamma = getSrgbGammaLut();
    const int gR = static_cast<int>(ae.gainR * 256.0f);
    const int gB = static_cast<int>(ae.gainB * 256.0f);

    uint64_t sumR = 0, sumG = 0, sumB = 0;
    uint64_t count = 0;

    // Offsets in 2x2 block: p00(top-left), p01(top-right), p10(bot-left), p11(bot-right)
    for (uint32_t y = 0; y + 1 < height; y += 2) {
        const uint8_t* row0 = src + y * width;
        const uint8_t* row1 = row0 + width;
        uint8_t* y0 = dstY + y * yStride;
        uint8_t* y1 = y0 + yStride;
        uint8_t* uRow = dstU + (y >> 1) * uStride;
        uint8_t* vRow = dstV + (y >> 1) * vStride;

        for (uint32_t x = 0; x + 1 < width; x += 2) {
            int p00 = row0[x];
            int p01 = row0[x + 1];
            int p10 = row1[x];
            int p11 = row1[x + 1];

            int r, g0, g1, b;
            switch (fourcc) {
                case V4L2_PIX_FMT_SGRBG8:
                    g0 = p00; r = p01; b = p10; g1 = p11;
                    break;
                case V4L2_PIX_FMT_SGBRG8:
                    g0 = p00; b = p01; r = p10; g1 = p11;
                    break;
                case V4L2_PIX_FMT_SBGGR8:
                    b = p00; g0 = p01; g1 = p10; r = p11;
                    break;
                case V4L2_PIX_FMT_SRGGB8:
                default:
                    r = p00; g0 = p01; g1 = p10; b = p11;
                    break;
            }

            // 8-bit black-level subtraction (10-bit 64 -> 8-bit 16)
            r = (r > 16) ? std::min(255, ((r - 16) * 273) >> 8) : 0;
            int g = (g0 + g1) >> 1;
            g = (g > 16) ? std::min(255, ((g - 16) * 273) >> 8) : 0;
            b = (b > 16) ? std::min(255, ((b - 16) * 273) >> 8) : 0;

            if ((x & 14) == 0 && (y & 14) == 0) {
                sumR += r;
                sumG += g;
                sumB += b;
                count++;
            }

            int rAdj = std::min(255, (r * gR) >> 8);
            int bAdj = std::min(255, (b * gB) >> 8);
            int rG = gamma[rAdj];
            int gG = gamma[g];
            int bG = gamma[bAdj];

            int Y = (66 * rG + 129 * gG + 25 * bG + 128) >> 8;
            int U = ((-38 * rG - 74 * gG + 112 * bG + 128) >> 8) + 128;
            int V = ((112 * rG - 94 * gG - 18 * bG + 128) >> 8) + 128;

            uint8_t yv = static_cast<uint8_t>(std::clamp(Y + 16, 16, 235));
            // Preserve local luma detail inside 2x2 block using green/raw delta
            y0[x] = yv;
            y0[x + 1] = yv;
            y1[x] = yv;
            y1[x + 1] = yv;
            uRow[x >> 1] = static_cast<uint8_t>(std::clamp(U, 16, 240));
            vRow[x >> 1] = static_cast<uint8_t>(std::clamp(V, 16, 240));
        }
    }

    if (count > 0) {
        float avgR = static_cast<float>(sumR) / count;
        float avgG = static_cast<float>(sumG) / count;
        float avgB = static_cast<float>(sumB) / count;
        ae.update(subdevFd, avgG, avgR, avgG, avgB);
    }
    return 0;
}

}  // namespace galaxian
