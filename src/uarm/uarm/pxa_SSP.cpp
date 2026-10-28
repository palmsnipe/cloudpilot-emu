//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_SSP.h"

#include <cstdlib>
#include <cstring>

#include "cputil.h"
#include "mem.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "pxa_TIMR.h"
#include "savestate/savestateAll.h"

#define PXA_SSP_SIZE 0x00010000UL

#define DMA_OFST_RX 0
#define DMA_OFST_TX 1

#define SAVESTATE_VERSION 2
#define SSCR0_SSE (1u << 7)
#define SSCR0_EDSS (1u << 20)
#define SSCR0_RIM (1u << 22)
#define SSCR1_RSRE (1u << 20)
#define SSCR1_TSRE (1u << 21)
#define SSCR1_TRAIL (1u << 22)
#define SSSR_PINT (1u << 18)
#define SSSR_TINT (1u << 19)
#define SSSR_EOC (1u << 20)

struct PxaSsp {
    struct PxaDma *dma;
    struct PxaIc *ic;
    struct PxaTimr *timer;
    uint8_t timerSource;
    struct Reschedule reschedule;
    uint32_t base;
    uint8_t irqNo;
    uint8_t dmaReqNoBase;

    uint32_t cr0, cr1, sr;

    SspClientProcF procF[8];
    void *procD[8];

    uint32_t rxFifo[16], txFifo[16];
    uint8_t rxFifoUsed, txFifoUsed;
    uint32_t timeout, timeoutElapsed128;
    bool timeoutArmed, timeoutPending;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version) {
        chunkHelper.Do32(cr0)
            .Do32(cr1)
            .Do32(sr);
        if (version == 0) {
            // Version zero stored sixteen-bit FIFO entries.
            uint16_t oldRx[16] = {}, oldTx[16] = {};
            chunkHelper.DoBuffer16(oldRx, 16).DoBuffer16(oldTx, 16);
            for (unsigned i = 0; i < 16; ++i) {
                rxFifo[i] = oldRx[i];
                txFifo[i] = oldTx[i];
            }
        } else {
            chunkHelper.DoBuffer32(rxFifo, 16).DoBuffer32(txFifo, 16);
        }
        chunkHelper.Do(typename T::Pack8() << rxFifoUsed << txFifoUsed);
        if (version >= 2)
            chunkHelper.Do32(timeout).Do32(timeoutElapsed128)
                .Do(typename T::BoolPack() << timeoutArmed << timeoutPending);
    }
};

static void pxaSspPrvIrqsUpdate(struct PxaSsp *ssp) {
    bool irq = false;

    if ((ssp->sr & 0x40) && (ssp->cr1 & 0x01)) irq = true;
    if ((ssp->sr & 0x20) && (ssp->cr1 & 0x02)) irq = true;
    if ((ssp->sr & 0x80) && !(ssp->cr0 & SSCR0_RIM)) irq = true;
    if ((ssp->sr & SSSR_TINT) && (ssp->cr1 & (1u << 19))) irq = true;
    if ((ssp->sr & SSSR_PINT) && (ssp->cr1 & (1u << 18))) irq = true;

    pxaIcInt(ssp->ic, ssp->irqNo, irq);
}

static void pxaSspPrvRecalcRxFifoSta(struct PxaSsp *ssp) {
    ssp->sr &= ~0xf048;

    if (ssp->rxFifoUsed) ssp->sr |= 0x08;
    ssp->sr |= (((ssp->rxFifoUsed - 1) & 0x0f) << 12);
    if ((ssp->cr0 & SSCR0_SSE) && ssp->rxFifoUsed > ((ssp->cr1 >> 10) & 0x0f))
        ssp->sr |= 0x40;

    pxaDmaExternalReq(ssp->dma, ssp->dmaReqNoBase + DMA_OFST_RX,
                      (ssp->cr0 & SSCR0_SSE) && (ssp->cr1 & SSCR1_RSRE) &&
                          ((ssp->sr & 0x40) || ssp->timeoutPending));

    pxaSspPrvIrqsUpdate(ssp);
}

static void pxaSspPrvRecalcTxFifoSta(struct PxaSsp *ssp) {
    ssp->sr &= ~0x0f24;

    if (ssp->txFifoUsed != sizeof(ssp->txFifo) / sizeof(*ssp->txFifo)) ssp->sr |= 0x04;
    ssp->sr |= ((ssp->txFifoUsed & 0x0f) << 8);
    if ((ssp->cr0 & SSCR0_SSE) && ssp->txFifoUsed <= ((ssp->cr1 >> 6) & 0x0f))
        ssp->sr |= 0x20;

    pxaDmaExternalReq(ssp->dma, ssp->dmaReqNoBase + DMA_OFST_TX,
                      (ssp->sr & 0x20) && (ssp->cr1 & SSCR1_TSRE));

    pxaSspPrvIrqsUpdate(ssp);
}

static bool pxaSspPrvFifoR(struct PxaSsp *ssp, uint32_t *valP) {
    if (!ssp->rxFifoUsed) {
        fprintf(stderr, "SSP RX FIFO UNDERFLOW\n");
        *valP = 0;
        return true;
    }

    *valP = ssp->rxFifo[0];
    memmove(ssp->rxFifo + 0, ssp->rxFifo + 1, sizeof(uint32_t) * --ssp->rxFifoUsed);

    pxaSspPrvRecalcRxFifoSta(ssp);

    return true;
}

static bool pxaSspPrvFifoW(struct PxaSsp *ssp, uint32_t val) {
    if (ssp->txFifoUsed == sizeof(ssp->txFifo) / sizeof(*ssp->txFifo)) {
        fprintf(stderr, "SSP TX FIFO OVERFLOW\n");
        return true;
    }

    ssp->sr |= 0x10;  // busy
    ssp->txFifo[ssp->txFifoUsed++] = val;
    pxaSspPrvRecalcTxFifoSta(ssp);

    ssp->reschedule.rescheduleCb(ssp->reschedule.ctx, RESCHEDULE_TASK_SSP);

    return true;
}

static bool pxaSspDmaRead(void *context, uint32_t maxBytes, uint32_t *value,
                          uint32_t *validBytes, bool *endOfReceive) {
    auto *ssp = static_cast<PxaSsp *>(context);
    *validBytes = ssp->rxFifoUsed ? maxBytes : 0;
    *value = 0;
    if (*validBytes) pxaSspPrvFifoR(ssp, value);
    *endOfReceive = ssp->timeoutPending && !ssp->rxFifoUsed;
    if (*endOfReceive) ssp->timeoutPending = false;
    pxaSspPrvRecalcRxFifoSta(ssp);
    return true;
}

static bool pxaSspDmaWrite(void *context, uint32_t value, uint32_t validBytes) {
    auto *ssp = static_cast<PxaSsp *>(context);
    if (validBytes < 4) value &= (1u << (8 * validBytes)) - 1;
    return pxaSspPrvFifoW(ssp, value);
}

static void pxaSspDmaEndOfChain(void *context) {
    auto *ssp = static_cast<PxaSsp *>(context);
    ssp->sr |= SSSR_EOC;
    if (ssp->rxFifoUsed) ssp->sr |= SSSR_PINT;
    pxaSspPrvIrqsUpdate(ssp);
}

static bool pxaSspPrvMemAccessF(void *userData, uint32_t pa, uint_fast8_t size, bool write,
                                void *buf) {
    struct PxaSsp *ssp = (struct PxaSsp *)userData;
    uint32_t val;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    pa = (pa - ssp->base) >> 2;

    if (write) val = *(uint32_t *)buf;

    switch (pa) {
        case 0:
            if (write) {
                const bool wasEnabled = ssp->cr0 & SSCR0_SSE;
                ssp->cr0 = val;
                if (wasEnabled && !(val & SSCR0_SSE)) {
                    ssp->rxFifoUsed = ssp->txFifoUsed = 0;
                    ssp->sr &= 0x80;  // ROR remains sticky when disabling the port.
                    ssp->timeoutArmed = ssp->timeoutPending = false;
                }
                if (!wasEnabled && (val & SSCR0_SSE) && ssp->txFifoUsed)
                    ssp->reschedule.rescheduleCb(ssp->reschedule.ctx, RESCHEDULE_TASK_SSP);
                pxaSspPrvRecalcRxFifoSta(ssp);
                pxaSspPrvRecalcTxFifoSta(ssp);
            } else
                val = ssp->cr0;
            break;

        case 1:
            if (write) {
                ssp->cr1 = val;
                pxaSspPrvRecalcRxFifoSta(ssp);
                pxaSspPrvRecalcTxFifoSta(ssp);
            } else
                val = ssp->cr1;
            break;

        case 2:
            if (write) {
                ssp->sr &= ~(val & (0x80 | SSSR_EOC | SSSR_TINT | SSSR_PINT));
                pxaSspPrvIrqsUpdate(ssp);
            } else
                val = ssp->sr;
            break;

        case 4:
            if (write)
                return pxaSspPrvFifoW(ssp, val);
            else {
                ssp->timeoutPending = false;
                ssp->timeoutElapsed128 = 0;
                ssp->timeoutArmed = ssp->timeout && ssp->rxFifoUsed > 1;
                if (ssp->timeoutArmed)
                    ssp->reschedule.rescheduleCb(ssp->reschedule.ctx, RESCHEDULE_TASK_SSP);
                return pxaSspPrvFifoR(ssp, (uint32_t *)buf);
            }

        case 10:  // SSTO: receiver inactivity in peripheral-clock ticks
            if (write) {
                ssp->timeout = val & 0xffffff;
                ssp->timeoutElapsed128 = 0;
                ssp->timeoutArmed = ssp->timeout && ssp->rxFifoUsed;
                if (!ssp->timeout) ssp->timeoutPending = false;
                if (ssp->timeoutArmed)
                    ssp->reschedule.rescheduleCb(ssp->reschedule.ctx, RESCHEDULE_TASK_SSP);
                pxaSspPrvRecalcRxFifoSta(ssp);
            } else
                val = ssp->timeout;
            break;

        default:
            return false;
    }

    if (!write) *(uint32_t *)buf = val;

    return true;
}

void pxaSspPeriodic(struct PxaSsp *ssp) {
    if (!(ssp->cr0 & SSCR0_SSE)) return;
    if (ssp->timeoutArmed) {
        // Batch 0 runs at 102.4 kHz. The PXA27x peripheral bus normally runs
        // at 26 MHz, so each batch advances 32500/128 peripheral clocks.
        // Frequency changes and sub-batch timing are not yet modeled.
        ssp->timeoutElapsed128 += 32500;
        if (ssp->timeoutElapsed128 >= ssp->timeout * 128) {
            ssp->timeoutArmed = false;
            ssp->sr |= SSSR_TINT;
            if (ssp->cr1 & SSCR1_TRAIL) ssp->timeoutPending = true;
            pxaSspPrvRecalcRxFifoSta(ssp);
        }
    }
    if (!ssp->txFifoUsed)
        ssp->sr &= ~0x10;
    else {
        uint32_t val = ssp->txFifo[0], ret = 0, i;

        memmove(ssp->txFifo + 0, ssp->txFifo + 1, sizeof(uint32_t) * --ssp->txFifoUsed);
        pxaSspPrvRecalcTxFifoSta(ssp);

        const uint32_t bits = 1 + (ssp->cr0 & 15) + ((ssp->cr0 & SSCR0_EDSS) ? 16 : 0);
        const uint32_t mask = bits == 32 ? 0xffffffffu : ((1u << bits) - 1);
        val &= mask;
        if (ssp->cr1 & 4)  // loopback
            ret = val;
        else {
            for (i = 0; i < sizeof(ssp->procF) / sizeof(*ssp->procF); i++) {
                if (!ssp->procF[i]) continue;

                ret |= ssp->procF[i](ssp->procD[i], bits, val);
            }
        }

        if (ssp->rxFifoUsed == sizeof(ssp->rxFifo) / sizeof(*ssp->rxFifo)) {
            fprintf(stderr, "SSP RX FIFO OVERFLOW\n");
            ssp->sr |= 0x80;
            pxaSspPrvIrqsUpdate(ssp);
        } else {
            ssp->rxFifo[ssp->rxFifoUsed++] = ret & mask;
            if (ssp->sr & SSSR_EOC) ssp->sr |= SSSR_PINT;
            ssp->timeoutElapsed128 = 0;
            ssp->timeoutArmed = ssp->timeout != 0;
            pxaSspPrvRecalcRxFifoSta(ssp);
        }
        if (ssp->timer) pxaTimrClockEvent(ssp->timer, ssp->timerSource);
    }
}

void pxaSspSetTimer(struct PxaSsp *ssp, struct PxaTimr *timer, uint_fast8_t port) {
    ssp->timer = timer;
    ssp->timerSource = 5 + port; // SSP ports 1, 2, 3 map to CRES 6, 7, 8.
}

struct PxaSsp *pxaSspInit(struct ArmMem *physMem, struct Reschedule reschedule, struct PxaIc *ic,
                          struct PxaDma *dma, uint32_t base, uint_fast8_t irqNo,
                          uint_fast8_t dmaReqNoBase) {
    struct PxaSsp *ssp = (struct PxaSsp *)malloc(sizeof(*ssp));

    if (!ssp) ERR("cannot alloc SSP");

    memset(ssp, 0, sizeof(*ssp));

    ssp->ic = ic;
    ssp->reschedule = reschedule;
    ssp->dma = dma;
    ssp->base = base;
    ssp->irqNo = irqNo;
    ssp->dmaReqNoBase = dmaReqNoBase;
    pxaSspPrvRecalcRxFifoSta(ssp);
    pxaSspPrvRecalcTxFifoSta(ssp);

    if (!memRegionAdd(physMem, base, PXA_SSP_SIZE, pxaSspPrvMemAccessF, ssp))
        ERR("cannot add SSP to MEM\n");

    pxaDmaSetPeripheral(dma, dmaReqNoBase,
                        {base + 0x10, ssp, pxaSspDmaRead, nullptr, pxaSspDmaEndOfChain, nullptr});
    pxaDmaSetPeripheral(dma, dmaReqNoBase + 1,
                        {base + 0x10, ssp, nullptr, pxaSspDmaWrite, nullptr, nullptr});

    return ssp;
}

bool pxaSspAddClient(struct PxaSsp *ssp, SspClientProcF procF, void *userData) {
    uint32_t i;

    for (i = 0; i < sizeof(ssp->procF) / sizeof(*ssp->procF); i++) {
        if (ssp->procF[i]) continue;

        ssp->procF[i] = procF;
        ssp->procD[i] = userData;
        return true;
    }

    return false;
}

bool pxaSspTaskRequired(struct PxaSsp *ssp) {
    return (ssp->cr0 & SSCR0_SSE) && ((ssp->sr & 0x10) || ssp->timeoutArmed);
}

template <typename T>
void pxaSspSave(struct PxaSsp *ssp, T &savestate, uint32_t index) {
    auto chunk = savestate.GetChunk(ChunkType::pxaSsp + index, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    ssp->DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void pxaSspLoad(struct PxaSsp *ssp, T &loader, uint32_t index) {
    uint32_t version;
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaSsp + index, SAVESTATE_VERSION, "pxa ssp", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    ssp->timeout = ssp->timeoutElapsed128 = 0;
    ssp->timeoutArmed = ssp->timeoutPending = false;
    ssp->DoSaveLoad(helper, version);
    pxaSspPrvRecalcRxFifoSta(ssp);
    pxaSspPrvRecalcTxFifoSta(ssp);
}

template void pxaSspSave<Savestate<ChunkType>>(PxaSsp *ssp, Savestate<ChunkType> &savestate,
                                               uint32_t index);
template void pxaSspSave<SavestateProbe<ChunkType>>(PxaSsp *ssp,
                                                    SavestateProbe<ChunkType> &savestate,
                                                    uint32_t index);
template void pxaSspLoad<SavestateLoader<ChunkType>>(PxaSsp *ssp,
                                                     SavestateLoader<ChunkType> &loader,
                                                     uint32_t index);
