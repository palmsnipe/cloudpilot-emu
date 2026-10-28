//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_TIMR.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "pxa_GPIO.h"
#include "savestate/savestateAll.h"

#define PXA_TIMR_BASE 0x40A00000UL
#define PXA_TIMR_SIZE 0x00010000UL

#define SAVESTATE_VERSION 6

#define PXA255_TIMR_BASE_HZ 3686400ULL
#define PXA270_TIMR_BASE_HZ 3250000ULL

struct PxaTimr {
    struct PxaIc *ic;
    struct Reschedule reschedule;
    struct PxaGpio *gpio;

    uint32_t OSMR[12];  // Match Register 0-11
    uint32_t OSCR;     // Counter Register
    uint32_t OSCR4[8];  // Counter Registers 4-11
    uint16_t OMCR4[8];  // Match Control Registers 4-11
    uint64_t fractionalTicks4[8];
    bool matchArmed4[8];
    bool counterRunning4[8];
    bool syncPending4[8];
    bool channelOutput[2];
    uint32_t OSNR;
    bool pxa270;
    bool watchdogResetPending;
    uint16_t OIER;      // Interrupt Enable
    uint8_t OWER;      // Watchdog enable
    uint16_t OSSR;      // Status Register

    uint32_t interruptsSuspendCount;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version);
};

static const uint32_t pxaTimrClockHz[8] = {0, 32768, 1000, 1, 1000000, 0, 0, 0};

static uint64_t pxaTimrBaseFrequency(const struct PxaTimr *timr) {
    return timr->pxa270 ? PXA270_TIMR_BASE_HZ : PXA255_TIMR_BASE_HZ;
}

static uint_fast8_t pxaTimrPrvCounterForMatch(const struct PxaTimr *timr,
                                              uint_fast8_t idx) {
    if (idx == 0 || idx == 4 || (timr->OMCR4[idx] & 0x80)) return idx;
    return idx < 4 ? 0 : 4;
}

static uint32_t pxaTimrPrvCounterFrequency(const struct PxaTimr *timr, uint_fast8_t idx) {
    const uint16_t control = timr->OMCR4[idx];

    if (!timr->counterRunning4[idx]) return 0;
    if (idx >= 4 && (control & 0x100)) return 0;
    if (idx != 0 && idx != 4 && !(control & 0x80)) return 0;

    return pxaTimrClockHz[control & 7];
}

static bool pxaTimrPrvCounterActive(const struct PxaTimr *timr, uint_fast8_t idx) {
    return timr->counterRunning4[idx] &&
           (idx == 0 || idx == 4 || (timr->OMCR4[idx] & 0x80));
}

static void pxaTimrPrvRaiseLowerInts(struct PxaTimr *timr) {
    if (timr->interruptsSuspendCount > 0) {
        pxaIcInt(timr->ic, PXA_I_TIMR0, false);
        pxaIcInt(timr->ic, PXA_I_TIMR1, false);
        pxaIcInt(timr->ic, PXA_I_TIMR2, false);
        pxaIcInt(timr->ic, PXA_I_TIMR3, false);
        pxaIcInt(timr->ic, PXA_I_TIMR4_11, false);
    } else {
        pxaIcInt(timr->ic, PXA_I_TIMR0, (timr->OSSR & 1) != 0);
        pxaIcInt(timr->ic, PXA_I_TIMR1, (timr->OSSR & 2) != 0);
        pxaIcInt(timr->ic, PXA_I_TIMR2, (timr->OSSR & 4) != 0);
        pxaIcInt(timr->ic, PXA_I_TIMR3, (timr->OSSR & 8) != 0);
        if (timr->pxa270)
            pxaIcInt(timr->ic, PXA_I_TIMR4_11, (timr->OSSR & 0xff0) != 0);
    }
}

static void pxaTimrPrvCheckMatchSingleStep(struct PxaTimr *timr, uint_fast8_t idx) {
    uint_fast8_t v = 1UL << idx;

    if (timr->OSCR == timr->OSMR[idx]) {
        if (idx == 3 && (timr->OWER & 1)) {
            timr->watchdogResetPending = true;
            return;
        }

        if (timr->OIER & v) timr->OSSR |= v;
    }
}

static void pxaTimrPrvCheckMatchMultiStep(struct PxaTimr *timr, uint_fast8_t idx, uint32_t oscrOld,
                                          uint32_t batchedTicks) {
    uint_fast8_t v = 1UL << idx;

    const uint32_t distance = timr->OSMR[idx] - oscrOld;
    if (distance != 0 && batchedTicks >= distance) {
        if (idx == 3 && (timr->OWER & 1)) {
            timr->watchdogResetPending = true;
            return;
        }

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

static void pxaTimrPrvAdvanceCounter(struct PxaTimr *timr, uint_fast8_t i,
                                     uint64_t increments) {
    if (timr->syncPending4[i] && increments) {
        timr->syncPending4[i] = false;
        timr->OSCR4[i] = 0;
        --increments;
        for (uint_fast8_t match = 0; match < 8; ++match) {
            const uint16_t mask = 1u << (match + 4);
            if (pxaTimrPrvCounterForMatch(timr, match) == i &&
                !timr->OSMR[match + 4] && (timr->OIER & mask)) timr->OSSR |= mask;
        }
    }
    if (!increments) return;
    const uint32_t start = timr->OSCR4[i];
    const uint32_t ownMatch = timr->OSMR[i + 4];
    const uint32_t ownDelta32 = ownMatch - start;
    const uint64_t ownDistance = ownDelta32 ? ownDelta32 : (1ULL << 32);
    const bool ownMatched = ownDistance <= increments;
    const bool periodic = timr->OMCR4[i] & 0x40;
    const bool reset = timr->OMCR4[i] & 0x08;
    const uint64_t firstSpan = ownMatched && (!periodic || reset) ? ownDistance : increments;
    const uint64_t afterReset = ownMatched && periodic && reset ? increments - ownDistance : 0;
    const uint64_t period = ownMatch ? ownMatch : (1ULL << 32);

    if (i >= 6 && ownMatched) {
        const unsigned output = i - 6;
        const bool previous = timr->channelOutput[output];
        if (periodic) {
            const uint64_t repetition = reset ? period : (1ULL << 32);
            const uint64_t matches = 1 + (increments - ownDistance) / repetition;
            if (matches & 1) timr->channelOutput[output] = !previous;
        } else {
            timr->channelOutput[output] = false;
        }
        if (timr->gpio && previous != timr->channelOutput[output])
            pxaGpioTimerOutputsChanged(timr->gpio);
    }

    // Several match registers may observe the same counter. Their match
    // flags are sticky, so all repeated periods can be handled at once.
    for (uint_fast8_t match = 0; match < 8; ++match) {
        if (pxaTimrPrvCounterForMatch(timr, match) != i) continue;
        const uint32_t target = timr->OSMR[match + 4];
        const uint32_t delta32 = target - start;
        const uint64_t distance = delta32 ? delta32 : (1ULL << 32);
        bool hit = distance <= firstSpan;
        if (!hit && afterReset) {
            const uint64_t fromZero = target ? target : (1ULL << 32);
            hit = fromZero <= period && fromZero <= afterReset;
        }
        const uint16_t mask = 1u << (match + 4);
        if (hit && (timr->OIER & mask)) timr->OSSR |= mask;
    }

    if (ownMatched && !periodic) {
        timr->OSCR4[i] = reset ? 0 : ownMatch;
        timr->counterRunning4[i] = false;
        timr->matchArmed4[i] = false;
    } else if (ownMatched && reset) {
        timr->OSCR4[i] = afterReset % period;
    } else {
        timr->OSCR4[i] = start + increments;
    }
}

static void pxaTimrPrvUpdateExtended(struct PxaTimr *timr, uint32_t batchedTicks) {
    if (!timr->pxa270) return;

    for (uint_fast8_t i = 0; i < 8; i++) {
        const uint32_t frequency = pxaTimrPrvCounterFrequency(timr, i);
        if (frequency == 0) continue;

        const uint64_t scaledTicks =
            timr->fractionalTicks4[i] + (uint64_t)batchedTicks * frequency;
        const uint64_t increments = scaledTicks / pxaTimrBaseFrequency(timr);
        timr->fractionalTicks4[i] = scaledTicks % pxaTimrBaseFrequency(timr);
        if (!increments) continue;

        pxaTimrPrvAdvanceCounter(timr, i, increments);
    }

    pxaTimrPrvRaiseLowerInts(timr);
}

static void pxaTimrPrvCheckExtendedWrite(struct PxaTimr *timr, uint_fast8_t counter,
                                          int matchOnly = -1) {
    for (uint_fast8_t match = 0; match < 8; ++match) {
        if (matchOnly >= 0 && match != matchOnly) continue;
        if (pxaTimrPrvCounterForMatch(timr, match) != counter) continue;
        const uint16_t mask = 1u << (match + 4);
        if (timr->OSCR4[counter] == timr->OSMR[match + 4] && (timr->OIER & mask))
            timr->OSSR |= mask;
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
                pxaTimrPrvCheckMatchSingleStep(timr, pa);
                pxaTimrPrvRaiseLowerInts(timr);
                break;

            case 4:
                timr->OSCR = val;
                pxaTimrPrvUpdateSingleStep(timr);
                break;

            case 5:
                timr->OSSR = timr->OSSR & ~val;
                pxaTimrPrvRaiseLowerInts(timr);
                break;

            case 6:
                timr->OWER = val & 1;
                break;

            case 7:
                timr->OIER = val & (timr->pxa270 ? 0x0fff : 0x000f);
                pxaTimrPrvRaiseLowerInts(timr);
                break;

            case 16 ... 23:
                if (timr->pxa270) {
                    const uint_fast8_t index = pa - 16;
                    timr->OSCR4[index] = val;
                    timr->fractionalTicks4[index] = 0;
                    timr->syncPending4[index] = false;
                    if (index == 0 || index == 4 || (timr->OMCR4[index] & 0x80)) {
                        timr->counterRunning4[index] = true;
                        timr->matchArmed4[index] = true;
                    }
                    pxaTimrPrvCheckExtendedWrite(timr, index);
                }
                break;

            case 32 ... 39:
                if (timr->pxa270) {
                    const uint_fast8_t index = pa - 32;
                    timr->OSMR[index + 4] = val;
                    pxaTimrPrvCheckExtendedWrite(timr, pxaTimrPrvCounterForMatch(timr, index), index);
                }
                break;

            case 48 ... 55:
                if (timr->pxa270) {
                    const uint_fast8_t index = pa - 48;
                    timr->OMCR4[index] = val & (index < 4 ? 0x00ff : 0x03ff);
                    timr->fractionalTicks4[index] = 0;
                    timr->syncPending4[index] = false;
                    if (index >= 6 && !(val & 0x40) && timr->channelOutput[index - 6]) {
                        timr->channelOutput[index - 6] = false;
                        if (timr->gpio) pxaGpioTimerOutputsChanged(timr->gpio);
                    }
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

            case 8:
                if (timr->pxa270) val = timr->OSNR;
                break;

            case 16 ... 23:
                if (timr->pxa270) {
                    const uint_fast8_t index = pa - 16;
                    if ((index == 5 || index == 7) && (timr->OMCR4[index] & 0x200))
                        timr->OSNR = timr->OSCR4[index - 1];
                    val = timr->OSCR4[index];
                }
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

struct PxaTimr *pxaTimrInit(struct ArmMem *physMem, struct PxaIc *ic, bool pxa270) {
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
    if (!batchedTicks || timr->watchdogResetPending) return;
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

void pxaTimrClockEvent(struct PxaTimr *timr, uint_fast8_t source, uint32_t events) {
    if (!timr->pxa270 || source < 5 || source > 9 || !events) return;
    for (uint_fast8_t i = 0; i < 8; ++i) {
        const unsigned resolution = (timr->OMCR4[i] & 7) | ((timr->OMCR4[i] & 0x100) >> 5);
        if (resolution == source && pxaTimrPrvCounterActive(timr, i) &&
            (source == 5 || i >= 4))
            pxaTimrPrvAdvanceCounter(timr, i, events);
    }
    pxaTimrPrvRaiseLowerInts(timr);
}

void pxaTimrExternalSync(struct PxaTimr *timr, uint_fast8_t input) {
    if (!timr->pxa270 || input > 1) return;
    bool scheduled = false;
    for (uint_fast8_t i = 0; i < 8; ++i) {
        if (pxaTimrPrvCounterActive(timr, i) &&
            ((timr->OMCR4[i] >> 4) & 3) == input + 1) {
            timr->syncPending4[i] = true;
            scheduled = true;
        }
    }
    if (scheduled && timr->reschedule.rescheduleCb)
        timr->reschedule.rescheduleCb(timr->reschedule.ctx, RESCHEDULE_TASK_TIMER);
}

void pxaTimrSetReschedule(struct PxaTimr *timr, struct Reschedule reschedule) {
    timr->reschedule = reschedule;
}

void pxaTimrSetGpio(struct PxaTimr *timr, struct PxaGpio *gpio) { timr->gpio = gpio; }

bool pxaTimrOutputLevel(const struct PxaTimr *timr, uint_fast8_t output) {
    return output < 2 && timr->channelOutput[output];
}

bool pxaTimrTakeWatchdogReset(struct PxaTimr *timr) {
    const bool pending = timr->watchdogResetPending;
    timr->watchdogResetPending = false;
    return pending;
}

uint32_t pxaTimrTicksToNextInterrupt(struct PxaTimr *timr) {
    if (timr->watchdogResetPending) return 1;
    uint32_t ticksToNextInterrupt = ~0;

    for (size_t i = 0; i < 4; i++) {
        const uint8_t v = 1UL << i;

        if ((timr->OIER & v) == 0 && !(i == 3 && (timr->OWER & 1))) continue;
        if ((timr->OSSR & v) != 0) return 1;

        const uint32_t delta = timr->OSMR[i] - timr->OSCR;

        if (delta < ticksToNextInterrupt && delta != 0) ticksToNextInterrupt = delta;
    }

    if (!timr->pxa270) return ticksToNextInterrupt;

    for (uint_fast8_t i = 0; i < 8; i++) {
        const uint16_t mask = 1U << (i + 4);

        if (!(timr->OIER & mask)) continue;
        if (timr->OSSR & mask) return 1;

        const uint_fast8_t counter = pxaTimrPrvCounterForMatch(timr, i);
        const uint32_t frequency = pxaTimrPrvCounterFrequency(timr, counter);
        if (frequency == 0) continue;

        const uint32_t delta32 = timr->OSMR[i + 4] - timr->OSCR4[counter];
        uint64_t delta = delta32 ? delta32 : (1ULL << 32);
        if (timr->syncPending4[counter]) delta = 1;
        else if (i != counter) {
            const uint32_t ownMatch = timr->OSMR[counter + 4];
            const uint32_t ownDelta32 = ownMatch - timr->OSCR4[counter];
            const uint64_t ownDelta = ownDelta32 ? ownDelta32 : (1ULL << 32);
            const bool periodic = timr->OMCR4[counter] & 0x40;
            const bool reset = timr->OMCR4[counter] & 0x08;
            if (ownDelta < delta && (!periodic || reset)) {
                if (!periodic) continue;
                const uint32_t target = timr->OSMR[i + 4];
                const uint64_t fromZero = target ? target : (1ULL << 32);
                const uint64_t period = ownMatch ? ownMatch : (1ULL << 32);
                if (fromZero > period) continue;
                delta = ownDelta + fromZero;
            }
        }

        const uint64_t scaledDelta = delta * pxaTimrBaseFrequency(timr);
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
    if (version < 3 && version > 0 && timr->pxa270) {
        // Preserve the represented fraction of a derived tick from the old
        // PXA255-rate scaling when restoring an existing PXA270 session.
        for (auto &fraction : timr->fractionalTicks4)
            fraction = fraction * PXA270_TIMR_BASE_HZ / PXA255_TIMR_BASE_HZ;
    }
    if (version == 0 && timr->pxa270) {
        // Older savestates predate the PXA270 timer 4-11 model. Palm OS leaves
        // timer 4 running as its 1 MHz free-running timebase after boot.
        timr->OSCR4[0] = 1;
        timr->OMCR4[0] = 0xc4;
        timr->matchArmed4[0] = true;
    }
    if (version < 4) {
        timr->OSNR = 0;
        for (unsigned i = 0; i < 8; ++i)
            timr->counterRunning4[i] = (timr->OMCR4[i] & 7) &&
                (i == 0 || i == 4 || (timr->OMCR4[i] & 0x80)) &&
                ((timr->OMCR4[i] & 0x40) || timr->matchArmed4[i]);
    }
    pxaTimrPrvRaiseLowerInts(timr);
    if (timr->gpio) pxaGpioTimerOutputsChanged(timr->gpio);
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
    if (version > 1)
        chunkHelper.DoBool(watchdogResetPending);
    else
        watchdogResetPending = false;
    if (version > 3)
        chunkHelper.DoBuffer(counterRunning4, sizeof(counterRunning4)).Do32(OSNR);
    if (version > 4)
        chunkHelper.DoBuffer(syncPending4, sizeof(syncPending4));
    else
        memset(syncPending4, 0, sizeof(syncPending4));
    if (version > 5)
        chunkHelper.DoBuffer(channelOutput, sizeof(channelOutput));
    else
        memset(channelOutput, 0, sizeof(channelOutput));
}

template void pxaTimrSave<Savestate<ChunkType>>(PxaTimr *timr, Savestate<ChunkType> &savestate);
template void pxaTimrSave<SavestateProbe<ChunkType>>(PxaTimr *timr,
                                                     SavestateProbe<ChunkType> &savestate);
template void pxaTimrLoad<SavestateLoader<ChunkType>>(PxaTimr *timr,
                                                      SavestateLoader<ChunkType> &loader);
