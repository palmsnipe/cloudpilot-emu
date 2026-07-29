#include "pxa270_CIF.h"

#include <cstdlib>
#include <cstring>

#include "cputil.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "soc_DMA.h"
#include "soc_IC.h"
#include "soc_I2C.h"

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
constexpr uint32_t kFrameCooldownTicks = 500;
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
    struct SocDma* dma;
    struct SocIc* ic;
};

static uint32_t pxaCifChannelBytes(const PxaCif* cif, uint32_t channel) {
    const uint32_t pixelsPerLine = ((cif->registers[0x04 / 4] >> 15) & 0x7ff) + 1;
    const uint32_t linesPerFrame = (cif->registers[0x0c / 4] & 0x7ff) + 1;
    const uint32_t pixelsPerFrame = pixelsPerLine * linesPerFrame;

    if (!(cif->registers[0x04 / 4] & kCicr1PlanarYcbcr))
        return channel == 0 ? pixelsPerFrame * 2 : 0;

    return channel == 0 ? pixelsPerFrame : pixelsPerFrame / 2;
}

static void pxaCifUpdateIrq(PxaCif* cif) {
    if (!cif->captureStarted) {
        socIcInt(cif->ic, PXA_I_CIF, false);
        return;
    }
    const uint32_t interruptMask = cif->registers[kCicr0 / 4] & 0x3ff;
    socIcInt(cif->ic, PXA_I_CIF, !!(cif->registers[kCisr / 4] & ~interruptMask));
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

    socDmaExternalReq(cif->dma, DMA_CMR_QCIF_RX_0,
                      enabled && cif->fifoBytes[0] < pxaCifChannelBytes(cif, 0));
    socDmaExternalReq(cif->dma, DMA_CMR_QCIF_RX_1,
                      enabled && cif->fifoBytes[1] < pxaCifChannelBytes(cif, 1));
    socDmaExternalReq(cif->dma, DMA_CMR_QCIF_RX_2,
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
                static constexpr uint32_t values[] = {kPurpleY, kPurpleCb, kPurpleCr};
                value = channel == 0 &&
                                !(cif->registers[0x04 / 4] & kCicr1PlanarYcbcr)
                            ? kPurpleUyvy
                            : values[channel];
                cif->captureStarted = true;
                cif->fifoBytes[channel] += 4;

                if (cif->fifoBytes[0] >= pxaCifChannelBytes(cif, 0) &&
                    cif->fifoBytes[1] >= pxaCifChannelBytes(cif, 1) &&
                    cif->fifoBytes[2] >= pxaCifChannelBytes(cif, 2)) {
                    cif->frameComplete = true;
                    cif->frameCooldown = kFrameCooldownTicks;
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
    pxaCifUpdateDma(cif);
    pxaCifUpdateIrq(cif);
}

void pxaCifPeriodic(struct PxaCif* cif) {
    if (cif->frameComplete && cif->frameCooldown > 0 && --cif->frameCooldown == 0) {
        memset(cif->fifoBytes, 0, sizeof(cif->fifoBytes));
        cif->frameComplete = false;
        cif->registers[kCisr / 4] |= kCisrStartOfFrame;
        pxaCifUpdateIrq(cif);
    }
    pxaCifUpdateDma(cif);
}

struct PxaCif* pxaCifInit(struct ArmMem* physMem, struct SocDma* dma, struct SocIc* ic,
                          struct SocI2c* i2c, bool attachSensor) {
    auto* cif = static_cast<PxaCif*>(calloc(1, sizeof(PxaCif)));
    if (!cif) ERR("cannot allocate PXA270 CIF");

    cif->dma = dma;
    cif->ic = ic;
    pxaCifReset(cif);

    if (!memRegionAdd(physMem, kBase, kSize, pxaCifAccess, cif))
        ERR("cannot add PXA270 CIF to memory map");
    if (attachSensor && !socI2cDeviceAdd(i2c, pxaCifSensorI2c, cif))
        ERR("cannot attach OV9640 camera sensor to I2C");

    return cif;
}
