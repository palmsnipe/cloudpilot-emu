//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_GPIO.h"

#include <cstdlib>
#include <cstring>

#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "pxa_PwrClk.h"
#include "pxa_TIMR.h"
#include "pxa270_KPC.h"
#include "savestate/savestateAll.h"

#define PXA_GPIO_BASE 0x40E00000UL
#define PXA_GPIO_SIZE 0x00001000UL

#define SAVESTATE_VERSION 1

struct PxaGpio {
    struct PxaIc *ic;
    struct PxaPwrClk *power;
    struct PxaTimr *timer;
    struct PxaKpc *keypad;
    uint8_t socRev, nGpios;

    uint32_t latches[4];    // what pxa wants to be outputting
    uint32_t inputs[4];     // what pxa is receiving	[only set by the pxaGpioSetState() API]
    uint32_t levels[4];     // what pxa sees (it differs from above for IN pins)
    uint32_t dirs[4];       // 1 = output
    uint32_t riseDet[4];    // 1 = rise detect
    uint32_t fallDet[4];    // 1 = fall detect
    uint32_t detStatus[4];  // 1 = detect happened
    uint32_t AFRs[8];  // 1, 2, 3 = alt funcs. sometimes 1 is gpio and 0 is alt func (pxa 26x only)
    uint32_t heldLevels[4], heldDirs[4];
    bool holding;

    GpioChangedNotifF notifF[121];
    void *notifD[121];

    GpioDirsChangedF dirNotifF;
    void *dirNotifD;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version) {
        chunkHelper.DoBuffer32(latches, sizeof(latches) >> 2)
            .DoBuffer32(inputs, sizeof(inputs) >> 2)
            .DoBuffer32(levels, sizeof(levels) >> 2)
            .DoBuffer32(dirs, sizeof(dirs) >> 2)
            .DoBuffer32(riseDet, sizeof(riseDet) >> 2)
            .DoBuffer32(fallDet, sizeof(fallDet) >> 2)
            .DoBuffer32(detStatus, sizeof(detStatus) >> 2)
            .DoBuffer32(AFRs, sizeof(AFRs) >> 2);
        if (version > 0)
            chunkHelper.DoBuffer32(heldLevels, 4).DoBuffer32(heldDirs, 4).DoBool(holding);
    }
};

static void pxaGpioPrvRecalcValues(struct PxaGpio *gpio, uint_fast8_t which) {
    if (which >= 4) {
        fprintf(stderr, "gpio overflow. halt\n");
        uarmAbort();
    }
    uint32_t val, newVal, oldVal = gpio->levels[which], t;

    val = gpio->holding ? gpio->heldDirs[which] : gpio->dirs[which];
    const uint32_t outputs = gpio->holding ? gpio->heldLevels[which] : gpio->latches[which];
    newVal = (outputs & val) | (gpio->inputs[which] & (~val));
    if (which == 0 && gpio->power && pxaPwrClkGpioResetEnabled(gpio->power)) {
        if (pxaPwrClkGpioResetAsserted(gpio->power)) newVal &= ~2u;
        else newVal |= 2;
    }
    if (which == 3) newVal &= 0x01ffffff;

    if (gpio->timer && !gpio->holding) {
        struct OutputPin { uint8_t pin, alt, output; };
        static constexpr OutputPin pins[] = {
            {9, 3, 0}, {11, 1, 0}, {108, 1, 0}, {10, 3, 1}, {12, 1, 1},
        };
        for (const auto &pin : pins) {
            if (pin.pin / 32 != which || !pxaGpioAltConfigured(gpio, pin.pin, pin.alt, true))
                continue;
            const uint32_t bit = 1u << (pin.pin & 31);
            if (pxaTimrOutputLevel(gpio->timer, pin.output)) newVal |= bit;
            else newVal &= ~bit;
        }
    }
    if (gpio->keypad && !gpio->holding) {
        struct OutputPin { uint8_t pin, alt, column; };
        static constexpr OutputPin pins[] = {
            {103, 2, 0}, {104, 2, 1}, {105, 2, 2}, {106, 2, 3}, {107, 2, 4},
            {108, 2, 5}, {35, 2, 6}, {40, 1, 6}, {96, 3, 6}, {22, 1, 7}, {41, 1, 7},
        };
        for (const auto& pin : pins) {
            if (pin.pin / 32 != which || !pxaGpioAltConfigured(gpio, pin.pin, pin.alt, true))
                continue;
            const uint32_t bit = 1u << (pin.pin & 31);
            if (pxaKpcOutputLevel(gpio->keypad, pin.column)) newVal |= bit;
            else newVal &= ~bit;
        }
    }

    // Publish the level before notifying clients: a pin callback can change
    // another input in this bank and recursively recalculate it.
    gpio->levels[which] = newVal;
    if (newVal != oldVal && (!gpio->power || pxaPwrClkGpioReceiversEnabled(gpio->power))) {
        const uint32_t wentHi = newVal & ~oldVal;
        const uint32_t wentLo = oldVal & ~newVal;
        gpio->detStatus[which] |= (wentHi & gpio->riseDet[which]) | (wentLo & gpio->fallDet[which]);
    }

    // process change notifs
    t = newVal ^ oldVal;
    while (t) {
        uint32_t bit = 31 - __builtin_clz(t), num = 32 * which + bit;

        t &= ~(1u << bit);

        if (num < gpio->nGpios && gpio->notifF[num])
            gpio->notifF[num](gpio->notifD[num], num, !!(oldVal & (1u << bit)),
                              !!(newVal & (1u << bit)));
    }

    // -- even AFRs read input value
    /*
    val = 3;
    bit = 1;
    for (i = 0; i < 16; i++, val <<= 2, bit <<= 1) {
            if (gpio->AFRs[(which << 1) + 0] & val)
                    newVal &=~ bit;	//all AFRs read as zero to CPU
    }

    val = 3;
    for (i = 16; i < 32; i++, val <<= 2, bit <<= 1) {

            if (gpio->socRev != 1 || which != 2 || i < 86 - 32) {

                    if (gpio->AFRs[(which << 1) + 1] & val)
                            newVal &=~ bit;	//all AFRs read as zero to CPU
            }
            else {

                    uint32_t valLoBit = val &~ (val << 1);

                    if ((gpio->AFRs[(which << 1) + 1] & val) == valLoBit)
                            newVal &=~ bit;	//all AFRs read as zero to CPU
            }
    }
    */

}

static void pxaGpioPrvRecalcIntrs(struct PxaGpio *gpio) {
    pxaIcInt(gpio->ic, PXA_I_GPIO_all,
             gpio->detStatus[3] || gpio->detStatus[2] || gpio->detStatus[1] ||
                 (gpio->detStatus[0] & ~3));
    pxaIcInt(gpio->ic, PXA_I_GPIO_1, (gpio->detStatus[0] & 2) != 0);
    pxaIcInt(gpio->ic, PXA_I_GPIO_0, (gpio->detStatus[0] & 1) != 0);
}

static bool pxaGpioPrvMemAccessF(void *userData, uint32_t pa, uint_fast8_t size, bool write,
                                 void *buf) {
    struct PxaGpio *gpio = (struct PxaGpio *)userData;
    uint32_t val = 0, paOfst = pa & 3;
    bool dirsChanged = false;

    pa = (pa - PXA_GPIO_BASE) >> 2;

    if (write) {
        if (size != 4) {
            fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                    write ? "write" : "read", size, (unsigned long)pa);
            return false;  // we do not support non-word accesses
        }

        val = *(uint32_t *)buf;

        switch (pa) {
            case 64:
                pa -= 61;  // make the math work
                // fallthrough
            case 0:
            case 1:
            case 2:

                break;

            case 67:
                pa -= 61;  // make the math work
                // fallthrough
            case 3:
            case 4:
            case 5:
                pa -= 3;
                gpio->dirs[pa] = val;
                dirsChanged = true;
                goto recalc;

            case 70:
                pa -= 61;  // make the math work
                // fallthrough
            case 6:
            case 7:
            case 8:
                pa -= 6;
                gpio->latches[pa] |= val;
                goto recalc;

            case 73:
                pa -= 61;  // make the math work
                // fallthrough
            case 9:
            case 10:
            case 11:
                pa -= 9;
                gpio->latches[pa] &= ~val;
                goto recalc;

            case 76:
                pa -= 61;  // make the math work
                // fallthrough
            case 12:
            case 13:
            case 14:
                pa -= 12;
                gpio->riseDet[pa] = val;
                break;

            case 79:
                pa -= 61;  // make the math work
                // fallthrough
            case 15:
            case 16:
            case 17:
                pa -= 15;
                gpio->fallDet[pa] = val;
                break;

            case 82:
                pa -= 61;  // make the math work
                // fallthrough
            case 18:
            case 19:
            case 20:
                pa -= 18;
                gpio->detStatus[pa] &= ~val;
                goto trigger_intrs;

            case 21:
            case 22:
            case 23:
            case 24:
            case 25:
            case 26:
            case 27:
            case 28:
                pa -= 21;
                gpio->AFRs[pa] = val;
                pa /= 2;
                goto recalc;
        }

        goto done;

    recalc:
        pxaGpioPrvRecalcValues(gpio, pa);
        if (dirsChanged && gpio->dirNotifF) gpio->dirNotifF(gpio->dirNotifD);

    trigger_intrs:
        pxaGpioPrvRecalcIntrs(gpio);
    } else {
        switch (pa) {
            case 64:
                pa -= 61;  // make the math work
                // fallthrough
            case 0:
            case 1:
            case 2:
                // Disabled input receivers have no valid sample. Represent it
                // as zero; physical outputs and PMU wake detection are separate.
                val = gpio->power && !pxaPwrClkGpioReceiversEnabled(gpio->power)
                          ? 0 : gpio->levels[pa];
                break;

            case 67:
                pa -= 61;  // make the math work
                // fallthrough
            case 3:
            case 4:
            case 5:
                val = gpio->dirs[pa - 3];
                break;

            case 70:
            case 73:
                pa -= 61;  // make the math work
                // fallthrough
            case 6:
            case 7:
            case 8:
            case 9:
            case 10:
            case 11:
                val = 0;
                break;

            case 76:
                pa -= 61;  // make the math work
                // fallthrough
            case 12:
            case 13:
            case 14:
                val = gpio->riseDet[pa - 12];
                break;

            case 79:
                pa -= 61;  // make the math work
                // fallthrough
            case 15:
            case 16:
            case 17:
                val = gpio->fallDet[pa - 15];
                break;

            case 82:
                pa -= 61;  // make the math work
                // fallthrough
            case 18:
            case 19:
            case 20:
                val = gpio->detStatus[pa - 18];
                break;

            case 21:
            case 22:
            case 23:
            case 24:
            case 25:
            case 26:
            case 27:
            case 28:
                val = gpio->AFRs[pa - 21];
                break;
        }

        // handle weird reads
        val >>= (8 * (paOfst & 3));

        if (size == 4)
            *(uint32_t *)buf = val;
        else if (size == 2)
            *(uint16_t *)buf = val;
        else if (size == 1)
            *(uint8_t *)buf = val;
    }

done:
    return true;
}

struct PxaGpio *pxaGpioInit(struct ArmMem *physMem, struct PxaIc *ic, uint_fast8_t socRev) {
    struct PxaGpio *gpio = (struct PxaGpio *)malloc(sizeof(*gpio));

    if (!gpio) ERR("cannot alloc GPIO");

    memset(gpio, 0, sizeof(*gpio));
    gpio->ic = ic;

    switch (gpio->socRev = socRev) {
        case 0:
            gpio->nGpios = 85;
            break;
        case 1:
            gpio->nGpios = 90;
            break;
        case 2:
            gpio->nGpios = 121;
            break;
    }

    if (!memRegionAdd(physMem, PXA_GPIO_BASE, PXA_GPIO_SIZE, pxaGpioPrvMemAccessF, gpio))
        ERR("cannot add GPIO to MEM\n");

    return gpio;
}

void pxaGpioSetState(struct PxaGpio *gpio, uint_fast8_t gpioNum, bool on) {
    uint32_t set = gpioNum >> 5;
    uint32_t v = 1UL << (gpioNum & 0x1F);
    uint32_t *p;

    if (gpioNum >= gpio->nGpios) return;

    p = gpio->inputs + set;
    const bool wasOn = (*p & v) != 0;
    if (on)
        *p |= v;
    else
        *p &= ~v;

    if (gpioNum == 1 && gpio->power) pxaPwrClkSetGpioReset(gpio->power, !on);
    pxaGpioPrvRecalcValues(gpio, set);
    const uint32_t directions = gpio->holding ? gpio->heldDirs[set] : gpio->dirs[set];
    if (gpio->power && wasOn != on && !(directions & v))
        pxaPwrClkGpioEdge(gpio->power, gpioNum, on);
    if (on && gpio->power) pxaPwrClkCheckKeyboardWake(gpio->power);
    if (gpio->timer && on && !wasOn &&
        (!gpio->power || pxaPwrClkGpioReceiversEnabled(gpio->power)) &&
        pxaGpioAltConfigured(gpio, gpioNum, 1, false)) {
        if (gpioNum == 13) pxaTimrClockEvent(gpio->timer, 5);
        if (gpioNum == 11 || gpioNum == 12) pxaTimrExternalSync(gpio->timer, gpioNum - 11);
    }
    pxaGpioPrvRecalcIntrs(gpio);
}

void pxaGpioClearDetectedEdges(struct PxaGpio *gpio) {
    memset(gpio->detStatus, 0, sizeof(gpio->detStatus));
    pxaGpioPrvRecalcIntrs(gpio);
}

void pxaGpioResetInputChanged(struct PxaGpio *gpio) {
    if (!gpio) return;
    pxaGpioPrvRecalcValues(gpio, 0);
    pxaGpioPrvRecalcIntrs(gpio);
}

void pxaGpioSetPowerManager(struct PxaGpio *gpio, struct PxaPwrClk *power) {
    gpio->power = power;
}

void pxaGpioSetTimer(struct PxaGpio *gpio, struct PxaTimr *timer) {
    gpio->timer = timer;
    if (timer) pxaTimrSetGpio(timer, gpio);
}

void pxaGpioTimerOutputsChanged(struct PxaGpio *gpio) {
    pxaGpioPrvRecalcValues(gpio, 0);
    pxaGpioPrvRecalcValues(gpio, 3);
    pxaGpioPrvRecalcIntrs(gpio);
}

void pxaGpioSetKeypad(struct PxaGpio* gpio, struct PxaKpc* keypad) { gpio->keypad = keypad; }

void pxaGpioKeypadOutputsChanged(struct PxaGpio* gpio) {
    for (unsigned bank = 0; bank < 4; ++bank) pxaGpioPrvRecalcValues(gpio, bank);
    pxaGpioPrvRecalcIntrs(gpio);
}

bool pxaGpioHighInputWithAlt(struct PxaGpio *gpio, uint_fast8_t pin, uint8_t altMask) {
    if (pin >= gpio->nGpios) return false;
    const uint32_t bit = 1u << (pin & 31);
    const uint_fast8_t alt = (gpio->AFRs[pin >> 4] >> (2 * (pin & 15))) & 3;
    // Wake detectors have an independent path which bypasses PSSR.RDH.
    return !(gpio->dirs[pin >> 5] & bit) && (gpio->inputs[pin >> 5] & bit) &&
           (altMask & (1u << alt));
}

bool pxaGpioAltConfigured(struct PxaGpio *gpio, uint_fast8_t pin, uint8_t alt, bool output) {
    if (pin >= gpio->nGpios) return false;
    const bool isOutput = (gpio->dirs[pin >> 5] & (1u << (pin & 31))) != 0;
    const uint_fast8_t selected = (gpio->AFRs[pin >> 4] >> (2 * (pin & 15))) & 3;
    return isOutput == output && selected == alt;
}

enum PxaGpioState pxaGpioGetState(struct PxaGpio *gpio, uint_fast8_t gpioNum) {
    uint32_t sSet = gpioNum >> 5;
    uint32_t bSet = gpioNum >> 4;
    uint32_t bShift = ((gpioNum & 0x0F) * 2);
    uint32_t sV = 1UL << (gpioNum & 0x1F);
    uint32_t bV = 3UL << bShift;
    uint_fast8_t afr;

    if (gpioNum >= gpio->nGpios) return PxaGpioStateNoSuchGpio;

    if (gpioNum == 1 && gpio->power && pxaPwrClkGpioResetEnabled(gpio->power))
        return PxaGpioStateHiZ;

    if (gpio->holding) {
        if (!(gpio->heldDirs[sSet] & sV)) return PxaGpioStateHiZ;
        return gpio->heldLevels[sSet] & sV ? PxaGpioStateHigh : PxaGpioStateLow;
    }

    afr = (gpio->AFRs[bSet] & bV) >> bShift;

    if (gpio->socRev == 1 && gpioNum > 85) {  // AFRS work a bit different here

        if (afr != 1) return (enum PxaGpioState)(afr + PxaGpioStateAFR0);
    } else {
        if (afr != 0) return (enum PxaGpioState)(afr + PxaGpioStateAFR0);
    }

    if (gpio->dirs[sSet] & sV)
        return (gpio->latches[sSet] & sV) ? PxaGpioStateHigh : PxaGpioStateLow;

    return PxaGpioStateHiZ;
}

void pxaGpioSetNotif(struct PxaGpio *gpio, uint_fast8_t gpioNum, GpioChangedNotifF notifF,
                     void *userData) {
    if (gpioNum >= gpio->nGpios) return;

    gpio->notifF[gpioNum] = notifF;
    gpio->notifD[gpioNum] = userData;
}

void pxaGpioSetDirsChangedNotif(struct PxaGpio *gpio, GpioDirsChangedF notifF, void *userData) {
    gpio->dirNotifF = notifF;
    gpio->dirNotifD = userData;
}

void pxaGpioEnterLowPower(struct PxaGpio* gpio, uint8_t mode, const uint32_t* sleepLevels) {
    if (!gpio || gpio->socRev != 2 || mode < 2) return;
    if (mode == 3 || mode == 7) memcpy(gpio->latches, sleepLevels, sizeof(gpio->latches));
    if (mode == 2 || mode == 3) {
        memcpy(gpio->heldDirs, gpio->dirs, sizeof(gpio->heldDirs));
        memcpy(gpio->heldLevels, mode == 2 ? gpio->levels : sleepLevels,
               sizeof(gpio->heldLevels));
        gpio->holding = true;
    } else gpio->holding = false; // PH does not hold pins in deep sleep.
    for (unsigned bank = 0; bank < 4; ++bank) pxaGpioPrvRecalcValues(gpio, bank);
    pxaGpioPrvRecalcIntrs(gpio);
}

void pxaGpioReleaseHold(struct PxaGpio* gpio) {
    if (!gpio || !gpio->holding) return;
    gpio->holding = false;
    for (unsigned bank = 0; bank < 4; ++bank) pxaGpioPrvRecalcValues(gpio, bank);
    if (gpio->keypad) pxaKpcRefreshMatrixPins(gpio->keypad);
    if (gpio->dirNotifF) gpio->dirNotifF(gpio->dirNotifD);
    pxaGpioPrvRecalcIntrs(gpio);
}

PxaGpioSleepState pxaGpioCaptureSleepState(struct PxaGpio* gpio) {
    PxaGpioSleepState state{};
    memcpy(state.inputs, gpio->inputs, sizeof(state.inputs));
    memcpy(state.levels, gpio->levels, sizeof(state.levels));
    memcpy(state.heldLevels, gpio->heldLevels, sizeof(state.heldLevels));
    memcpy(state.heldDirs, gpio->heldDirs, sizeof(state.heldDirs));
    state.holding = gpio->holding;
    return state;
}

void pxaGpioRestoreSleepState(struct PxaGpio* gpio, const PxaGpioSleepState& state) {
    memcpy(gpio->inputs, state.inputs, sizeof(state.inputs));
    memcpy(gpio->levels, state.levels, sizeof(state.levels));
    memcpy(gpio->heldLevels, state.heldLevels, sizeof(state.heldLevels));
    memcpy(gpio->heldDirs, state.heldDirs, sizeof(state.heldDirs));
    gpio->holding = state.holding;
    for (unsigned bank = 0; bank < 4; ++bank) pxaGpioPrvRecalcValues(gpio, bank);
    pxaGpioPrvRecalcIntrs(gpio);
}

template <typename T>
void pxaGpioSave(struct PxaGpio *gpio, T &savestate) {
    auto chunk = savestate.GetChunk(ChunkType::pxaGpio, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    gpio->DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void pxaGpioLoad(struct PxaGpio *gpio, T &loader) {
    uint32_t version;
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaGpio, SAVESTATE_VERSION, "pxa gpio", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    gpio->holding = false;
    gpio->DoSaveLoad(helper, version);
    if (!version && gpio->power) pxaPwrClkRestoreLegacyGpioHold(gpio->power);
}

template void pxaGpioSave<Savestate<ChunkType>>(PxaGpio *gpio, Savestate<ChunkType> &savestate);
template void pxaGpioSave<SavestateProbe<ChunkType>>(PxaGpio *gpio,
                                                     SavestateProbe<ChunkType> &savestate);
template void pxaGpioLoad<SavestateLoader<ChunkType>>(PxaGpio *gpio,
                                                      SavestateLoader<ChunkType> &loader);
