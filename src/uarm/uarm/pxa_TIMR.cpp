//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_TIMR.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "savestate/savestateAll.h"

#define PXA_TIMR_BASE 0x40A00000UL
#define PXA_TIMR_SIZE 0x00010000UL

#define SAVESTATE_VERSION 1

#define PXA_TIMR_BASE_HZ 3686400ULL

struct PxaTimr {
    struct SocIc *ic;

    uint32_t OSMR[12];  // Match Register 0-11
    uint32_t OSCR;     // Counter Register
    uint32_t OSCR4[8];  // Counter Registers 4-11
    uint16_t OMCR4[8];  // Match Control Registers 4-11
    uint64_t fractionalTicks4[8];
    bool matchArmed4[8];
    bool pxa270;
    uint16_t OIER;      // Interrupt Enable
    uint8_t OWER;      // Watchdog enable
    uint16_t OSSR;      // Status Register

    uint32_t interruptsSuspendCount;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version);
};

static const uint32_t pxaTimrClockHz[8] = {0, 32768, 1000, 1, 1000000, 0, 0, 0};

static uint_fast8_t pxaTimrPrvCounterForMatch(const struct PxaTimr *timr,
                                              uint_fast8_t idx) {
    if (timr->OMCR4[idx] & 0x80) return idx;
    if (idx < 4) return 0;
    return idx & ~1;
}

static uint32_t pxaTimrPrvCounterFrequency(const struct PxaTimr *timr, uint_fast8_t idx) {
    const uint16_t control = timr->OMCR4[idx];

    if (idx >= 4 && (control & 0x100)) return 0;
    if (idx != 0 && !(control & 0x80) && (idx < 4 || (idx & 1))) return 0;

    return pxaTimrClockHz[control & 7];
}

static void pxaTimrPrvRaiseLowerInts(struct PxaTimr *timr) {
    if (timr->interruptsSuspendCount > 0) {
        socIcInt(timr->ic, PXA_I_TIMR0, false);
        socIcInt(timr->ic, PXA_I_TIMR1, false);
        socIcInt(timr->ic, PXA_I_TIMR2, false);
        socIcInt(timr->ic, PXA_I_TIMR3, false);
        socIcInt(timr->ic, PXA_I_TIMR4_11, false);
    } else {
        socIcInt(timr->ic, PXA_I_TIMR0, (timr->OSSR & 1) != 0);
        socIcInt(timr->ic, PXA_I_TIMR1, (timr->OSSR & 2) != 0);
        socIcInt(timr->ic, PXA_I_TIMR2, (timr->OSSR & 4) != 0);
        socIcInt(timr->ic, PXA_I_TIMR3, (timr->OSSR & 8) != 0);
        if (timr->pxa270)
            socIcInt(timr->ic, PXA_I_TIMR4_11, (timr->OSSR & 0xff0) != 0);
    }
}

static void pxaTimrPrvCheckMatchSingleStep(struct PxaTimr *timr, uint_fast8_t idx) {
    uint_fast8_t v = 1UL << idx;

    if (timr->OSCR == timr->OSMR[idx]) {
        if (idx == 3 && timr->OWER) ERR("WDT fires\n");

        if (timr->OIER & v) timr->OSSR |= v;
    }
}

static void pxaTimrPrvCheckMatchMultiStep(struct PxaTimr *timr, uint_fast8_t idx, uint32_t oscrOld,
                                          uint32_t batchedTicks) {
    uint_fast8_t v = 1UL << idx;

    if (batchedTicks >= (uint32_t)(timr->OSMR[idx] - oscrOld)) {
        if (idx == 3 && timr->OWER) ERR("WDT fires\n");

        if (timr->OIER & v) timr->OSSR |= v;
    }
}

static void pxaTimrPrvUpdateSingleStep(struct PxaTimr *timr) {
    uint_fast8_t i;

    for (i = 0; i < 4; i++) pxaTimrPrvCheckMatchSingleStep(timr, i);

    pxaTimrPrvRaiseLowerInts(timr);
}

static void pxaTimrPrvUpdateMultiStep(struct PxaTimr *timr, uint32_t oscrOld,
                                      uint32_t batchedTicks) {
    uint_fast8_t i;

    for (i = 0; i < 4; i++) pxaTimrPrvCheckMatchMultiStep(timr, i, oscrOld, batchedTicks);

    pxaTimrPrvRaiseLowerInts(timr);
}

static void pxaTimrPrvUpdateExtended(struct PxaTimr *timr, uint32_t batchedTicks) {
    if (!timr->pxa270) return;

    uint32_t oldCounters[8];
    uint32_t increments[8] = {};

    memcpy(oldCounters, timr->OSCR4, sizeof(oldCounters));

    for (uint_fast8_t i = 0; i < 8; i++) {
        const uint32_t frequency = pxaTimrPrvCounterFrequency(timr, i);
        if (frequency == 0) continue;

        const uint64_t scaledTicks =
            timr->fractionalTicks4[i] + (uint64_t)batchedTicks * frequency;
        increments[i] = scaledTicks / PXA_TIMR_BASE_HZ;
        timr->fractionalTicks4[i] = scaledTicks % PXA_TIMR_BASE_HZ;
        timr->OSCR4[i] += increments[i];
    }

    for (uint_fast8_t i = 0; i < 8; i++) {
        if (!timr->matchArmed4[i]) continue;

        const uint_fast8_t counter = pxaTimrPrvCounterForMatch(timr, i);
        const uint32_t increment = increments[counter];
        if (increment == 0) continue;

        const uint32_t delta = timr->OSMR[i + 4] - oldCounters[counter];
        if (delta == 0 || delta > increment) continue;

        const uint16_t mask = 1U << (i + 4);
        if (timr->OIER & mask) timr->OSSR |= mask;

        if (timr->OMCR4[i] & 0x08) {
            timr->OSCR4[counter] = increment - delta;
            oldCounters[counter] = 0;
        }

        if (!(timr->OMCR4[i] & 0x40)) timr->matchArmed4[i] = false;
    }

    pxaTimrPrvRaiseLowerInts(timr);
}

static bool pxaTimrPrvMemAccessF(void *userData, uint32_t pa, uint_fast8_t size, bool write,
                                 void *buf) {
    struct PxaTimr *timr = (struct PxaTimr *)userData;
    uint32_t val = 0;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;  // we do not support non-word accesses
    }

    pa = (pa - PXA_TIMR_BASE) >> 2;

    if (write) {
        val = *(uint32_t *)buf;

        switch (pa) {
            case 0:
            case 1:
            case 2:
            case 3:
                timr->OSMR[pa] = val;
                pxaTimrPrvUpdateSingleStep(timr);
                break;

            case 4:
                timr->OSCR = val;
                break;

            case 5:
                timr->OSSR = timr->OSSR & ~val;
                pxaTimrPrvUpdateSingleStep(timr);
                break;

            case 6:
                timr->OWER = val;
                break;

            case 7:
                timr->OIER = val & (timr->pxa270 ? 0x0fff : 0x000f);
                pxaTimrPrvUpdateSingleStep(timr);
                break;

            case 16 ... 23:
                if (timr->pxa270) {
                    const uint_fast8_t index = pa - 16;
                    timr->OSCR4[index] = val;
                    timr->fractionalTicks4[index] = 0;
                }
                break;

            case 32 ... 39:
                if (timr->pxa270) {
                    const uint_fast8_t index = pa - 32;
                    timr->OSMR[index + 4] = val;
                    timr->matchArmed4[index] = true;
                }
                break;

            case 48 ... 55:
                if (timr->pxa270) {
                    const uint_fast8_t index = pa - 48;
                    timr->OMCR4[index] = val & (index < 4 ? 0x00ff : 0x03ff);
                    timr->fractionalTicks4[index] = 0;
                    timr->matchArmed4[index] = true;
                }
                break;
        }
    } else {
        switch (pa) {
            case 0:
            case 1:
            case 2:
            case 3:
                val = timr->OSMR[pa];
                break;

            case 4:
                val = timr->OSCR;
                break;

            case 5:
                val = timr->OSSR;
                break;

            case 6:
                val = timr->OWER;
                break;

            case 7:
                val = timr->OIER;
                break;

            case 16 ... 23:
                if (timr->pxa270) val = timr->OSCR4[pa - 16];
                break;

            case 32 ... 39:
                if (timr->pxa270) val = timr->OSMR[pa - 28];
                break;

            case 48 ... 55:
                if (timr->pxa270) val = timr->OMCR4[pa - 48];
                break;
        }
        *(uint32_t *)buf = val;
    }

    return true;
}

struct PxaTimr *pxaTimrInit(struct ArmMem *physMem, struct SocIc *ic, bool pxa270) {
    struct PxaTimr *timr = (struct PxaTimr *)malloc(sizeof(*timr));

    if (!timr) ERR("cannot alloc OSTIMER");

    memset(timr, 0, sizeof(*timr));
    timr->ic = ic;
    timr->pxa270 = pxa270;

    if (!memRegionAdd(physMem, PXA_TIMR_BASE, PXA_TIMR_SIZE, pxaTimrPrvMemAccessF, timr))
        ERR("cannot add OSTIMER to MEM\n");

    return timr;
}

void pxaTimrTick(struct PxaTimr *timr, uint32_t batchedTicks) {
    if (batchedTicks == 1) {
        timr->OSCR++;
        pxaTimrPrvUpdateSingleStep(timr);
    } else {
        const uint32_t oscrOld = timr->OSCR;
        timr->OSCR += batchedTicks;

        pxaTimrPrvUpdateMultiStep(timr, oscrOld, batchedTicks);
    }

    pxaTimrPrvUpdateExtended(timr, batchedTicks);
}

uint32_t pxaTimrTicksToNextInterrupt(struct PxaTimr *timr) {
    uint32_t ticksToNextInterrupt = ~0;

    for (size_t i = 0; i < 4; i++) {
        const uint8_t v = 1UL << i;

        if ((timr->OIER & v) == 0) continue;
        if ((timr->OSSR & v) != 0) return 1;

        const uint32_t delta = timr->OSMR[i] - timr->OSCR;

        if (delta < ticksToNextInterrupt && delta != 0) ticksToNextInterrupt = delta;
    }

    if (!timr->pxa270) return ticksToNextInterrupt;

    for (uint_fast8_t i = 0; i < 8; i++) {
        const uint16_t mask = 1U << (i + 4);

        if (!(timr->OIER & mask) || !timr->matchArmed4[i]) continue;
        if (timr->OSSR & mask) return 1;

        const uint_fast8_t counter = pxaTimrPrvCounterForMatch(timr, i);
        const uint32_t frequency = pxaTimrPrvCounterFrequency(timr, counter);
        if (frequency == 0) continue;

        const uint32_t delta = timr->OSMR[i + 4] - timr->OSCR4[counter];
        if (delta == 0) continue;

        const uint64_t scaledDelta = (uint64_t)delta * PXA_TIMR_BASE_HZ;
        const uint64_t remaining =
            scaledDelta > timr->fractionalTicks4[counter]
                ? scaledDelta - timr->fractionalTicks4[counter]
                : 1;
        uint64_t baseTicks = (remaining + frequency - 1) / frequency;
        if (baseTicks > UINT32_MAX) baseTicks = UINT32_MAX;

        if (baseTicks < ticksToNextInterrupt) ticksToNextInterrupt = baseTicks;
    }

    return ticksToNextInterrupt;
}

void pxaTimrSuspendInterrupts(struct PxaTimr *timr, bool suspendInterrupts) {
    if (suspendInterrupts) {
        timr->interruptsSuspendCount++;
    } else if (timr->interruptsSuspendCount > 0) {
        timr->interruptsSuspendCount--;
    }

    pxaTimrPrvRaiseLowerInts(timr);
}

template <typename T>
void pxaTimrSave(PxaTimr *timr, T &savestate) {
    auto chunk = savestate.GetChunk(ChunkType::pxaTimr, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    timr->DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void pxaTimrLoad(PxaTimr *timr, T &loader) {
    uint32_t version;
    auto chunk =
        loader.GetChunkOrFail(ChunkType::pxaTimr, SAVESTATE_VERSION, "pxaTimr", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    timr->DoSaveLoad(helper, version);
    if (version == 0 && timr->pxa270) {
        // Older savestates predate the PXA270 timer 4-11 model. Palm OS leaves
        // timer 4 running as its 1 MHz free-running timebase after boot.
        timr->OSCR4[0] = 1;
        timr->OMCR4[0] = 0xc4;
        timr->matchArmed4[0] = true;
    }
    pxaTimrPrvRaiseLowerInts(timr);
}

template <typename T>
void PxaTimr::DoSaveLoad(T &chunkHelper, uint32_t version) {
    uint8_t oierLow = OIER, ossrLow = OSSR;

    chunkHelper.Do32(OSMR[0]).Do32(OSMR[1]).Do32(OSMR[2]).Do32(OSMR[3]).Do32(OSCR).Do(
        typename T::Pack8() << oierLow << OWER << ossrLow);

    OIER = (OIER & 0xff00) | oierLow;
    OSSR = (OSSR & 0xff00) | ossrLow;

    if (version > 0) {
        uint8_t oierHigh = OIER >> 8, ossrHigh = OSSR >> 8;

        chunkHelper.DoBuffer32(OSMR + 4, 8)
            .DoBuffer32(OSCR4, 8)
            .DoBuffer16(OMCR4, 8)
            .DoBuffer64(fractionalTicks4, 8)
            .DoBuffer(matchArmed4, sizeof(matchArmed4))
            .Do(typename T::Pack8() << oierHigh << ossrHigh);

        OIER = oierLow | (oierHigh << 8);
        OSSR = ossrLow | (ossrHigh << 8);
    }
}

template void pxaTimrSave<Savestate<ChunkType>>(PxaTimr *timr, Savestate<ChunkType> &savestate);
template void pxaTimrSave<SavestateProbe<ChunkType>>(PxaTimr *timr,
                                                     SavestateProbe<ChunkType> &savestate);
template void pxaTimrLoad<SavestateLoader<ChunkType>>(PxaTimr *timr,
                                                      SavestateLoader<ChunkType> &loader);
