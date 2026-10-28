#include "pxa270_CIF.h"

#include <cstdlib>
#include <cstring>

#include "cputil.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "pxa_I2C.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint32_t kBase = 0x50000000;
constexpr uint32_t kSize = 0x1000;
constexpr uint32_t kCicr0 = 0x00;
constexpr uint32_t kCisr = 0x14;
constexpr uint32_t kCifr = 0x18;
constexpr uint32_t kCibr0 = 0x28;
constexpr uint32_t kCibr1 = 0x30;
constexpr uint32_t kCibr2 = 0x38;
constexpr uint32_t kCicr0DmaEnable = 1u << 31;
constexpr uint32_t kCicr0Enable = 1u << 28;
constexpr uint32_t kCicr0Disable = 1u << 27;
constexpr uint32_t kCisrQuickDisable = 1u << 6;
constexpr uint32_t kCisrDisableDone = 1u << 5;
constexpr uint32_t kCisrStartOfFrame = 1u << 4;
constexpr uint32_t kCisrEndOfFrame = 1u << 3;
constexpr uint32_t kCicr1PlanarYcbcr = 1u << 10;
constexpr uint32_t kPurpleY = 0x69696969;
constexpr uint32_t kPurpleCb = 0xd4d4d4d4;
constexpr uint32_t kPurpleCr = 0xebebebeb;
constexpr uint32_t kPurpleUyvy = 0x69eb69d4;
constexpr uint32_t kFrameCooldownTicks = 2;
constexpr uint8_t kOv9640WriteAddress = 0x60;
constexpr uint8_t kOv9640ReadAddress = 0x61;
}

struct PxaCif {
    uint32_t registers[16];
    uint8_t sensorRegisters[256];
    uint8_t sensorRegister;
    uint8_t sensorPhase;
    bool sensorSelected;
    bool sensorRead;
    uint32_t fifoBytes[3];
    uint32_t frameCooldown;
    bool frameComplete;
    bool captureStarted;
    bool frameFallback;
    uint8_t* rgbImage;
    uint32_t imageWidth;
    uint32_t imageHeight;
    uint8_t* frameData;
    uint32_t frameWidth;
    uint32_t frameHeight;
    bool framePlanar;
    bool frameDataDirty;
    struct PxaDma* dma;
    struct PxaIc* ic;
    struct Reschedule reschedule;
};

static uint32_t pxaCifChannelBytes(const PxaCif* cif, uint32_t channel) {
    const uint32_t pixelsPerLine = ((cif->registers[0x04 / 4] >> 15) & 0x7ff) + 1;
    const uint32_t linesPerFrame = (cif->registers[0x0c / 4] & 0x7ff) + 1;
    const uint32_t pixelsPerFrame = pixelsPerLine * linesPerFrame;

    if (!(cif->registers[0x04 / 4] & kCicr1PlanarYcbcr))
        return channel == 0 ? pixelsPerFrame * 2 : 0;

    return channel == 0 ? pixelsPerFrame : pixelsPerFrame / 2;
}

static void pxaCifClearFrame(PxaCif* cif) {
    free(cif->frameData);
    cif->frameData = nullptr;
    cif->frameWidth = 0;
    cif->frameHeight = 0;
    cif->framePlanar = false;
}

static uint8_t pxaCifClamp(int value) {
    if (value < 0) return 0;
    if (value > 255) return 255;
    return value;
}

struct PxaCifYuv {
    uint8_t y;
    uint8_t cb;
    uint8_t cr;
};

static PxaCifYuv pxaCifRgbToYuv(uint32_t red, uint32_t green, uint32_t blue) {
    return {
        .y = pxaCifClamp(((66 * red + 129 * green + 25 * blue + 128) >> 8) + 16),
        .cb = pxaCifClamp(((-38 * static_cast<int>(red) - 74 * static_cast<int>(green) +
                            112 * static_cast<int>(blue) + 128) >>
                           8) +
                          128),
        .cr = pxaCifClamp(((112 * static_cast<int>(red) - 94 * static_cast<int>(green) -
                            18 * static_cast<int>(blue) + 128) >>
                           8) +
                          128),
    };
}

struct PxaCifCrop {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
};

static PxaCifCrop pxaCifCrop(const PxaCif* cif, uint32_t width, uint32_t height) {
    PxaCifCrop crop{0, 0, cif->imageWidth, cif->imageHeight};

    if (static_cast<uint64_t>(cif->imageWidth) * height >
        static_cast<uint64_t>(cif->imageHeight) * width) {
        crop.width = static_cast<uint64_t>(cif->imageHeight) * width / height;
        crop.x = (cif->imageWidth - crop.width) / 2;
    } else {
        crop.height = static_cast<uint64_t>(cif->imageWidth) * height / width;
        crop.y = (cif->imageHeight - crop.height) / 2;
    }

    return crop;
}

static const uint8_t* pxaCifSampleRgb(const PxaCif* cif, const PxaCifCrop& crop, uint32_t x,
                                      uint32_t y, uint32_t width, uint32_t height) {
    const uint32_t sourceX =
        crop.x + static_cast<uint64_t>(2 * x + 1) * crop.width / (2 * width);
    const uint32_t sourceY =
        crop.y + static_cast<uint64_t>(2 * y + 1) * crop.height / (2 * height);

    return cif->rgbImage + (static_cast<size_t>(sourceY) * cif->imageWidth + sourceX) * 3;
}

static bool pxaCifPrepareFrame(PxaCif* cif) {
    const uint32_t width = ((cif->registers[0x04 / 4] >> 15) & 0x7ff) + 1;
    const uint32_t height = (cif->registers[0x0c / 4] & 0x7ff) + 1;
    const bool planar = cif->registers[0x04 / 4] & kCicr1PlanarYcbcr;
    if (cif->frameData && cif->frameWidth == width && cif->frameHeight == height &&
        cif->framePlanar == planar)
        return true;

    if (!cif->rgbImage) return false;
    pxaCifClearFrame(cif);

    const size_t pixels = static_cast<size_t>(width) * height;
    const size_t frameBytes = pixels * 2;
    cif->frameData = static_cast<uint8_t*>(calloc(frameBytes + 4, 1));
    if (!cif->frameData) return false;

    cif->frameWidth = width;
    cif->frameHeight = height;
    cif->framePlanar = planar;

    const PxaCifCrop crop = pxaCifCrop(cif, width, height);
    if (planar) {
        for (uint32_t y = 0; y < height; y++) {
            for (uint32_t x = 0; x < width; x++) {
                const uint8_t* rgb = pxaCifSampleRgb(cif, crop, x, y, width, height);
                cif->frameData[static_cast<size_t>(y) * width + x] =
                    pxaCifRgbToYuv(rgb[0], rgb[1], rgb[2]).y;
            }
        }

        const size_t chromaOffset = pixels;
        for (size_t pair = 0; pair < pixels / 2; pair++) {
            const size_t pixel = pair * 2;
            const uint32_t y = pixel / width;
            const uint32_t x = pixel % width;
            const uint8_t* rgb0 = pxaCifSampleRgb(cif, crop, x, y, width, height);
            const uint8_t* rgb1 =
                pxaCifSampleRgb(cif, crop, x + 1, y, width, height);
            const PxaCifYuv yuv =
                pxaCifRgbToYuv((rgb0[0] + rgb1[0]) / 2, (rgb0[1] + rgb1[1]) / 2,
                               (rgb0[2] + rgb1[2]) / 2);
            cif->frameData[chromaOffset + pair] = yuv.cb;
            cif->frameData[chromaOffset + pixels / 2 + pair] = yuv.cr;
        }
    } else {
        for (size_t pair = 0; pair < pixels / 2; pair++) {
            const size_t pixel = pair * 2;
            const uint32_t y = pixel / width;
            const uint32_t x = pixel % width;
            const uint8_t* rgb0 = pxaCifSampleRgb(cif, crop, x, y, width, height);
            const uint8_t* rgb1 =
                pxaCifSampleRgb(cif, crop, x + 1, y, width, height);
            const PxaCifYuv yuv0 = pxaCifRgbToYuv(rgb0[0], rgb0[1], rgb0[2]);
            const PxaCifYuv yuv1 = pxaCifRgbToYuv(rgb1[0], rgb1[1], rgb1[2]);
            const size_t offset = pair * 4;
            cif->frameData[offset] = (yuv0.cb + yuv1.cb) / 2;
            cif->frameData[offset + 1] = yuv0.y;
            cif->frameData[offset + 2] = (yuv0.cr + yuv1.cr) / 2;
            cif->frameData[offset + 3] = yuv1.y;
        }
    }

    return true;
}

static uint32_t pxaCifFrameWord(const PxaCif* cif, uint32_t channel) {
    const size_t pixels = static_cast<size_t>(cif->frameWidth) * cif->frameHeight;
    const size_t channelBytes = pxaCifChannelBytes(cif, channel);
    const size_t channelOffset = cif->fifoBytes[channel];
    size_t base = 0;
    if (cif->framePlanar) {
        if (channel == 1)
            base = pixels;
        else if (channel == 2)
            base = pixels + pixels / 2;
    }

    uint32_t value = 0;
    for (size_t i = 0; i < 4 && channelOffset + i < channelBytes; i++)
        value |= static_cast<uint32_t>(cif->frameData[base + channelOffset + i]) << (8 * i);

    return value;
}

static void pxaCifUpdateIrq(PxaCif* cif) {
    if (!cif->captureStarted) {
        pxaIcInt(cif->ic, PXA_I_CIF, false);
        return;
    }
    const uint32_t interruptMask = cif->registers[kCicr0 / 4] & 0x3ff;
    pxaIcInt(cif->ic, PXA_I_CIF, !!(cif->registers[kCisr / 4] & ~interruptMask));
}

static uint_fast8_t pxaCifSensorI2c(void* userData, enum ActionI2C action,
                                   uint_fast8_t value) {
    auto* cif = static_cast<PxaCif*>(userData);

    switch (action) {
        case i2cStart:
        case i2cRestart:
            cif->sensorSelected = false;
            cif->sensorPhase = 0;
            return 0;

        case i2cStop:
            cif->sensorSelected = false;
            return 0;

        case i2cTx:
            if (cif->sensorPhase == 0) {
                if (value != kOv9640WriteAddress && value != kOv9640ReadAddress) return 0;

                cif->sensorSelected = true;
                cif->sensorRead = value == kOv9640ReadAddress;
                cif->sensorPhase = 1;
                return 1;
            }

            if (!cif->sensorSelected || cif->sensorRead) return 0;
            if (cif->sensorPhase == 1) {
                cif->sensorRegister = value;
                cif->sensorPhase = 2;
            } else {
                cif->sensorRegisters[cif->sensorRegister++] = value;
            }
            return 1;

        case i2cRx:
            if (!cif->sensorSelected || !cif->sensorRead) return 0;
            return cif->sensorRegisters[cif->sensorRegister++];
    }

    return 0;
}

static void pxaCifUpdateDma(PxaCif* cif) {
    const bool enabled = (cif->registers[kCicr0 / 4] &
                          (kCicr0DmaEnable | kCicr0Enable)) ==
                             (kCicr0DmaEnable | kCicr0Enable) &&
                         !cif->frameComplete;

    pxaDmaExternalReq(cif->dma, DMA_CMR_QCIF_RX_0,
                      enabled && cif->fifoBytes[0] < pxaCifChannelBytes(cif, 0));
    pxaDmaExternalReq(cif->dma, DMA_CMR_QCIF_RX_1,
                      enabled && cif->fifoBytes[1] < pxaCifChannelBytes(cif, 1));
    pxaDmaExternalReq(cif->dma, DMA_CMR_QCIF_RX_2,
                      enabled && cif->fifoBytes[2] < pxaCifChannelBytes(cif, 2));
}

static bool pxaCifAccess(void* userData, uint32_t pa, uint_fast8_t size, bool write, void* buf) {
    auto* cif = static_cast<PxaCif*>(userData);
    if (size != 4) return false;

    const uint32_t offset = pa - kBase;
    if (offset >= sizeof(cif->registers) || (offset & 3) != 0) return false;

    uint32_t value = write ? *static_cast<uint32_t*>(buf) : 0;
    if (write) {
        switch (offset) {
            case kCicr0: {
                const uint32_t previous = cif->registers[offset / 4];
                cif->registers[offset / 4] = value;
                if ((previous & kCicr0Enable) && !(value & kCicr0Enable)) {
                    cif->registers[kCisr / 4] |= kCisrQuickDisable;
                    memset(cif->fifoBytes, 0, sizeof(cif->fifoBytes));
                    cif->frameCooldown = 0;
                    cif->frameComplete = false;
                    cif->captureStarted = false;
                    cif->frameFallback = false;
                }
                if (value & kCicr0Disable) {
                    cif->registers[offset / 4] &= ~kCicr0Enable;
                    cif->registers[kCisr / 4] |= kCisrDisableDone;
                }
                if (value & kCicr0Enable)
                    cif->registers[kCisr / 4] |= kCisrStartOfFrame;
                pxaCifUpdateDma(cif);
                pxaCifUpdateIrq(cif);
                break;
            }

            case kCisr:
                cif->registers[offset / 4] &= ~value;
                if ((cif->registers[kCicr0 / 4] & kCicr0Enable) && !cif->captureStarted)
                    cif->registers[offset / 4] |= kCisrEndOfFrame;
                pxaCifUpdateDma(cif);
                pxaCifUpdateIrq(cif);
                break;

            case kCifr:
                cif->registers[offset / 4] = value & 0x3f;
                break;

            case kCibr0:
            case kCibr1:
            case kCibr2:
                return false;

            default:
                cif->registers[offset / 4] = value;
                break;
        }
    } else {
        switch (offset) {
            case kCibr0:
            case kCibr1:
            case kCibr2: {
                const uint32_t channel = (offset - kCibr0) / 8;
                const uint32_t channelBytes = pxaCifChannelBytes(cif, channel);
                const bool hasData = cif->fifoBytes[channel] < channelBytes;
                static constexpr uint32_t values[] = {kPurpleY, kPurpleCb, kPurpleCr};
                const bool hasFrame = hasData && !cif->frameFallback && pxaCifPrepareFrame(cif);
                if (hasFrame)
                    value = pxaCifFrameWord(cif, channel);
                else {
                    if (hasData) cif->frameFallback = true;
                    value = channel == 0 &&
                                    !(cif->registers[0x04 / 4] & kCicr1PlanarYcbcr)
                                ? kPurpleUyvy
                                : values[channel];
                }
                cif->captureStarted = true;
                if (hasData)
                    cif->fifoBytes[channel] =
                        channelBytes - cif->fifoBytes[channel] < 4
                            ? channelBytes
                            : cif->fifoBytes[channel] + 4;
                pxaCifUpdateDma(cif);

                if (cif->fifoBytes[0] >= pxaCifChannelBytes(cif, 0) &&
                    cif->fifoBytes[1] >= pxaCifChannelBytes(cif, 1) &&
                    cif->fifoBytes[2] >= pxaCifChannelBytes(cif, 2)) {
                    cif->frameComplete = true;
                    cif->frameCooldown = kFrameCooldownTicks;
                    if (cif->reschedule.rescheduleCb)
                        cif->reschedule.rescheduleCb(cif->reschedule.ctx, RESCHEDULE_TASK_CIF);
                    cif->registers[kCisr / 4] |= kCisrEndOfFrame;
                    pxaCifUpdateDma(cif);
                    pxaCifUpdateIrq(cif);
                }
                break;
            }

            default:
                value = cif->registers[offset / 4];
                break;
        }
        *static_cast<uint32_t*>(buf) = value;
    }

    return true;
}

void pxaCifReset(struct PxaCif* cif) {
    pxaCifClearFrame(cif);
    memset(cif->registers, 0, sizeof(cif->registers));
    cif->registers[kCicr0 / 4] = 0x3ff;
    memset(cif->sensorRegisters, 0, sizeof(cif->sensorRegisters));
    cif->sensorRegisters[0x0a] = 0x96;
    cif->sensorRegisters[0x0b] = 0x48;
    cif->sensorRegister = 0;
    cif->sensorPhase = 0;
    cif->sensorSelected = false;
    cif->sensorRead = false;
    memset(cif->fifoBytes, 0, sizeof(cif->fifoBytes));
    cif->frameCooldown = 0;
    cif->frameComplete = false;
    cif->captureStarted = false;
    cif->frameFallback = false;
    cif->frameDataDirty = false;
    pxaCifUpdateDma(cif);
    pxaCifUpdateIrq(cif);
}

void pxaCifPeriodic(struct PxaCif* cif) {
    if (cif->frameComplete && cif->frameCooldown > 0 && --cif->frameCooldown == 0) {
        if (cif->frameDataDirty) {
            pxaCifClearFrame(cif);
            cif->frameDataDirty = false;
        }
        memset(cif->fifoBytes, 0, sizeof(cif->fifoBytes));
        cif->frameComplete = false;
        cif->frameFallback = false;
        cif->registers[kCisr / 4] |= kCisrStartOfFrame;
        pxaCifUpdateIrq(cif);
    }
    pxaCifUpdateDma(cif);
}

bool pxaCifTaskRequired(const struct PxaCif* cif) {
    return cif->frameComplete && cif->frameCooldown > 0;
}

bool pxaCifSetRgbImage(struct PxaCif* cif, const uint8_t* pixels, uint32_t width,
                       uint32_t height, uint32_t pitch) {
    if (!cif || !pixels || width == 0 || height == 0 || width > UINT32_MAX / 3 ||
        pitch < width * 3 || height > SIZE_MAX / (static_cast<size_t>(width) * 3))
        return false;

    const size_t imageBytes = static_cast<size_t>(width) * height * 3;
    auto* image = static_cast<uint8_t*>(realloc(cif->rgbImage, imageBytes));
    if (!image) return false;

    for (uint32_t y = 0; y < height; y++)
        memcpy(image + static_cast<size_t>(y) * width * 3,
               pixels + static_cast<size_t>(y) * pitch, width * 3);

    cif->rgbImage = image;
    cif->imageWidth = width;
    cif->imageHeight = height;
    if (cif->captureStarted && !cif->frameComplete)
        cif->frameDataDirty = true;
    else {
        pxaCifClearFrame(cif);
        cif->frameDataDirty = false;
    }

    return true;
}

struct PxaCif* pxaCifInit(struct ArmMem* physMem, struct PxaDma* dma, struct PxaIc* ic,
                          struct PxaI2c* i2c, bool attachSensor, struct Reschedule reschedule) {
    auto* cif = static_cast<PxaCif*>(calloc(1, sizeof(PxaCif)));
    if (!cif) ERR("cannot allocate PXA270 CIF");

    cif->dma = dma;
    cif->ic = ic;
    cif->reschedule = reschedule;
    pxaCifReset(cif);

    if (!memRegionAdd(physMem, kBase, kSize, pxaCifAccess, cif))
        ERR("cannot add PXA270 CIF to memory map");
    if (attachSensor && !pxaI2cDeviceAdd(i2c, pxaCifSensorI2c, cif))
        ERR("cannot attach OV9640 camera sensor to I2C");

    return cif;
}

size_t pxaCifSavestateFrameBytes(const struct PxaCif* cif) {
    return cif->frameData ? static_cast<size_t>(cif->frameWidth) * cif->frameHeight * 2 : 0;
}

template <typename T> void pxaCifSave(struct PxaCif* cif, T& state) {
    auto* chunk = state.GetChunk(ChunkType::pxa270cif, 0);
    if (!chunk) ERR("unable to allocate PXA270 camera chunk");
    SaveChunkHelper helper(*chunk);
    const uint32_t bytes = pxaCifSavestateFrameBytes(cif);
    helper.DoBuffer32(cif->registers, 16).DoBuffer(cif->sensorRegisters, 256)
        .Do8(cif->sensorRegister).Do8(cif->sensorPhase).DoBool(cif->sensorSelected)
        .DoBool(cif->sensorRead).DoBuffer32(cif->fifoBytes, 3).Do32(cif->frameCooldown)
        .DoBool(cif->frameComplete).DoBool(cif->captureStarted).DoBool(cif->frameFallback)
        .DoBool(cif->frameDataDirty).Do32(cif->frameWidth).Do32(cif->frameHeight)
        .DoBool(cif->framePlanar).Do32(bytes);
    if (bytes) helper.DoBuffer(cif->frameData, bytes);
}

template <typename T> void pxaCifLoad(struct PxaCif* cif, T& loader) {
    if (!loader.HasChunk(ChunkType::pxa270cif)) {
        pxaCifReset(cif);
        return;
    }
    auto* chunk = loader.GetChunkOrFail(ChunkType::pxa270cif, 0, "PXA270 camera");
    if (!chunk) return;
    uint32_t width = 0, height = 0, bytes = 0;
    bool planar = false;
    LoadChunkHelper helper(*chunk);
    helper.DoBuffer32(cif->registers, 16).DoBuffer(cif->sensorRegisters, 256)
        .Do8(cif->sensorRegister).Do8(cif->sensorPhase).DoBool(cif->sensorSelected)
        .DoBool(cif->sensorRead).DoBuffer32(cif->fifoBytes, 3).Do32(cif->frameCooldown)
        .DoBool(cif->frameComplete).DoBool(cif->captureStarted).DoBool(cif->frameFallback)
        .DoBool(cif->frameDataDirty).Do32(width).Do32(height).DoBool(planar).Do32(bytes);
    if (width > 2048 || height > 2048 ||
        (bytes != 0 && (width == 0 || height == 0 ||
                        bytes != static_cast<uint64_t>(width) * height * 2)) ||
        (bytes == 0 && (width != 0 || height != 0))) {
        loader.NotifyError();
        return;
    }
    pxaCifClearFrame(cif);
    if (bytes) {
        cif->frameData = static_cast<uint8_t*>(calloc(static_cast<size_t>(bytes) + 4, 1));
        if (!cif->frameData) {
            loader.NotifyError();
            return;
        }
        cif->frameWidth = width;
        cif->frameHeight = height;
        cif->framePlanar = planar;
        helper.DoBuffer(cif->frameData, bytes);
    }
    pxaCifUpdateDma(cif);
    pxaCifUpdateIrq(cif);
    if (pxaCifTaskRequired(cif) && cif->reschedule.rescheduleCb)
        cif->reschedule.rescheduleCb(cif->reschedule.ctx, RESCHEDULE_TASK_CIF);
}

template void pxaCifSave<Savestate<ChunkType>>(PxaCif*, Savestate<ChunkType>&);
template void pxaCifSave<SavestateProbe<ChunkType>>(PxaCif*, SavestateProbe<ChunkType>&);
template void pxaCifLoad<SavestateLoader<ChunkType>>(PxaCif*, SavestateLoader<ChunkType>&);
