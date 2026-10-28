//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_DMA.h"

#include <stdlib.h>
#include <string.h>

#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "savestate/savestateAll.h"

#define PXA_DMA_BASE 0x40000000UL
#define PXA_DMA_SIZE 0x00002000UL

#define REG_DAR 0  // descriptor
#define REG_SAR 1  // source
#define REG_TAR 2  // dest
#define REG_CR 3   // command
#define REG_CSR 4  // status

#define SAVESTATE_VERSION 1

struct PxaDmaChannel {
    uint32_t DAR;  // descriptor address register
    uint32_t SAR;  // source address register
    uint32_t TAR;  // target address register
    uint32_t CR;   // command register
    uint32_t CSR;  // control and status register

    bool dsAddrWriten;
    bool dtAddrWriten;
    bool dcmdAddrWritten;

    template <typename T>
    void DoSaveLoad(T& chunkHelper) {
        chunkHelper.Do32(DAR).Do32(SAR).Do32(TAR).Do32(CR).Do32(CSR).Do(
            typename T::BoolPack() << dsAddrWriten << dtAddrWriten << dcmdAddrWritten);
    }
};

struct PxaDma {
    struct PxaIc* ic;
    struct ArmMem* mem;
    struct Reschedule reschedule;

    uint32_t dalgn, dpcsr;
    uint32_t DINT;
    struct PxaDmaChannel channels[32];
    uint8_t CMR[75];  // channel map registers	[  we store lower 8 bits only :-)  ]
    // Request lines are level-sensitive and exist independently of DRCMR.
    bool requests[75];
    PxaDmaPeripheral peripherals[75];  // wiring, not guest state

    template <typename T>
    void DoSaveLoad(T& chunkHelper, uint32_t version) {
        chunkHelper.Do32(dalgn).Do32(dpcsr).Do32(DINT).DoBuffer(CMR, sizeof(CMR));

        for (size_t i = 0; i < 32; i++) channels[i].DoSaveLoad(chunkHelper);
        if (version > 0) chunkHelper.DoBuffer(requests, sizeof(requests));
    }
};

static void pxaDmaPrvChannelIrqRecalc(struct PxaDma* dma, uint_fast8_t channel) {
    dma->DINT &= ~(1u << channel);

    if (dma->channels[channel].CSR & 0x20000000ul) {  // stop irq enabled?

        if (dma->channels[channel].CSR & 0x8) {  // channel in stoped state

            dma->DINT |= 1u << channel;
        }
    }
    if (dma->channels[channel].CSR & 4) {  // endintr requested and on?

        dma->DINT |= 1u << channel;
    }
    if (dma->channels[channel].CSR & 2) {  // startintr requested and on?

        dma->DINT |= 1u << channel;
    }
    if (dma->channels[channel].CSR & 1) {  // busints on?

        dma->DINT |= 1u << channel;
    }
    if ((dma->channels[channel].CSR & 0x00800010ul) == 0x00800010ul) {
        // A peripheral request made after the channel stopped raises an
        // interrupt when RASIRQEN is enabled.
        dma->DINT |= 1u << channel;
    }
    if ((dma->channels[channel].CSR & 0x10000200u) == 0x10000200u)
        dma->DINT |= 1u << channel;

    pxaIcInt(dma->ic, PXA_I_DMA, !!dma->DINT);
}

static PxaDmaPeripheral* pxaDmaPrvPeripheral(struct PxaDma* dma, uint_fast8_t channel,
                                             uint32_t address, bool receive) {
    for (unsigned request = 0; request < sizeof(dma->CMR); ++request) {
        const uint8_t mapping = dma->CMR[request];
        auto& peripheral = dma->peripherals[request];
        if ((mapping & 0x80) && (mapping & 0x1f) == channel &&
            peripheral.address == address &&
            (receive ? peripheral.read != nullptr : peripheral.write != nullptr))
            return &peripheral;
    }
    return nullptr;
}

static bool pxaDmaPrvReadBytes(PxaDma* dma, uint32_t address, uint32_t count, uint32_t& value) {
    value = 0;
    for (uint32_t offset = 0; offset < count;) {
        const uint32_t remaining = count - offset;
        const uint32_t piece = remaining >= 4 && !((address + offset) & 3) ? 4 :
                               remaining >= 2 && !((address + offset) & 1) ? 2 : 1;
        uint32_t part = 0;
        if (!memAccess(dma->mem, address + offset, piece, false, &part)) return false;
        value |= part << (8 * offset);
        offset += piece;
    }
    return true;
}

static bool pxaDmaPrvWriteBytes(PxaDma* dma, uint32_t address, uint32_t count, uint32_t value) {
    for (uint32_t offset = 0; offset < count;) {
        const uint32_t remaining = count - offset;
        const uint32_t piece = remaining >= 4 && !((address + offset) & 3) ? 4 :
                               remaining >= 2 && !((address + offset) & 1) ? 2 : 1;
        uint32_t part = value >> (8 * offset);
        if (!memAccess(dma->mem, address + offset, piece, true, &part)) return false;
        offset += piece;
    }
    return true;
}

static void pxaDmaPrvChannelStop(struct PxaDma* dma, struct PxaDmaChannel* ch) {
    ch->dsAddrWriten = false;
    ch->dtAddrWriten = false;
    ch->dcmdAddrWritten = false;
    ch->CSR &= ~0x80000000ul;
    ch->CSR |= 0x08;
}

static bool pxaDmaPrvChannelRunningByCsrVal(uint32_t csr) {
    // previously was !(ch->CSR & 8)

    return (csr & 0x80000008ul) == 0x80000000ul;
}

static bool pxaDmaPrvChannelRunning(struct PxaDma* dma, struct PxaDmaChannel* ch) {
    return pxaDmaPrvChannelRunningByCsrVal(ch->CSR);
}

static void pxaDmaPrvRequestRecalc(struct PxaDma* dma, uint_fast8_t channel) {
    bool requested = false;

    for (uint_fast8_t i = 0; i < sizeof(dma->CMR); ++i) {
        const uint8_t mapping = dma->CMR[i];
        requested |= dma->requests[i] && (mapping & 0x80) && (mapping & 0x1f) == channel;
    }

    auto* ch = &dma->channels[channel];
    if (requested) {
        ch->CSR |= 0x100;
        if (!pxaDmaPrvChannelRunning(dma, ch) && !(ch->CSR & 0x10)) {
            ch->CSR |= 0x10;
            pxaDmaPrvChannelIrqRecalc(dma, channel);
        }
    } else {
        ch->CSR &= ~0x100;
    }
}

static void pxaDmaPrvChannelDescrFetch(
    struct PxaDma* dma,
    struct PxaDmaChannel* ch)  // you must call pxaDmaPrvChannelIrqRecalc() after this func
{
    uint32_t nextD, nextS, nextT, nextC, dar = ch->DAR & ~0x0f;

    if ((ch->DAR & 2) && (ch->CSR & 0x0400))  // branch mode
        dar += 32;

    if (!memAccess(dma->mem, dar + 0, 4, false, &nextD) ||
        !memAccess(dma->mem, dar + 4, 4, false, &nextS) ||
        !memAccess(dma->mem, dar + 8, 4, false, &nextT) ||
        !memAccess(dma->mem, dar + 12, 4, false, &nextC)) {
        // ERROR
        fprintf(stderr, "DMA descriptor fetch error\n");
        ch->CSR |= 1;  // signal bus error, not running

        pxaDmaPrvChannelStop(dma, ch);
    } else {
        ch->DAR = nextD;
        const uint32_t mask = (dma->dalgn & (1u << (ch - dma->channels))) ? ~0u : ~0x03u;
        ch->SAR = nextS & mask;
        // In compare-immediate mode the target field is data, not an
        // address, and its low bits must not be aligned away.
        ch->TAR = (nextC & 0x02800000u) == 0x02800000u ? nextT : nextT & mask;
        ch->CR = nextC;

        if (nextC & 0x00400000ul)  // start irq requested?
            ch->CSR |= 2;
    }

    // fprintf(stderr, "DESCR fetched from 0x%08x: {0x%08x 0x%08x 0x%08x 0x%08x}\n", dar, nextD,
    // nextS, nextT, nextC);
}

static bool pxaDmaPrvChannelCheckForEnd(
    struct PxaDma* dma, uint_fast8_t channel)  // return true if irq need updating after what we did
{
    struct PxaDmaChannel* ch = &dma->channels[channel];
    bool irqUpdate = false;

    if (!pxaDmaPrvChannelRunning(dma, ch))  // stopped? not much to do...
        return false;

    const bool compare = (ch->CR & 0x02000000u) != 0;
    if (compare || !(ch->CR & 0x1fff)) {
        if (compare) {
            uint32_t source = 0, target = ch->TAR;
            if (!memAccess(dma->mem, ch->SAR, 4, false, &source) ||
                (!(ch->CR & 0x00800000u) &&
                 !memAccess(dma->mem, ch->TAR, 4, false, &target))) {
                ch->CSR |= 1;
                pxaDmaPrvChannelStop(dma, ch);
                return true;
            }
            if (source == target) ch->CSR |= 0x400;
            else ch->CSR &= ~0x400u;
        }
        // fprintf(stderr, "channel %u ran out of data\n", channel);

        if (!compare && (ch->CR & 0x00200000ul)) {  // end irq requested?

            ch->CSR |= 4;
            irqUpdate = true;
        }

        if (ch->CSR & 0x40000000ul) {  // no descr fetch mode?	same as no descriptors

            // fprintf(stderr, "end cause no descr\n");
            pxaDmaPrvChannelStop(dma, ch);
            if (ch->CR & 0x20000000u) {
                auto* peripheral = pxaDmaPrvPeripheral(dma, channel, ch->SAR, true);
                if (peripheral && peripheral->endOfChain) peripheral->endOfChain(peripheral->context);
            }
            irqUpdate = true;
        } else if (ch->DAR & 1) {  // no more descriptors?

            // fprintf(stderr, "end cause DAR\n");
            pxaDmaPrvChannelStop(dma, ch);
            if (ch->CR & 0x20000000u) {
                auto* peripheral = pxaDmaPrvPeripheral(dma, channel, ch->SAR, true);
                if (peripheral && peripheral->endOfChain) peripheral->endOfChain(peripheral->context);
            }
            irqUpdate = true;
        } else {  // fetch next descriptor

            // fprintf(stderr, "fetching descriptor\n");
            pxaDmaPrvChannelDescrFetch(dma, ch);
            irqUpdate = true;
        }
    }

    return irqUpdate;
}

static bool pxaDmaPrvHandleEndOfReceive(PxaDma* dma, uint_fast8_t channel) {
    auto* ch = &dma->channels[channel];
    ch->CSR |= 0x200;
    if (!(ch->CSR & 0x40000000u)) {
        if (ch->CSR & 0x04000000u) { // EORSTOPEN takes priority over EORJMPEN.
            if (!(ch->CR & 0x1fff) && (ch->CR & 0x00200000u)) ch->CSR |= 4;
            pxaDmaPrvChannelStop(dma, ch);
            return true;
        }
        if (ch->CSR & 0x08000000u) {
            if (!(ch->CR & 0x1fff) && (ch->CR & 0x00200000u)) ch->CSR |= 4;
            if (ch->DAR & 1) {
                pxaDmaPrvChannelStop(dma, ch);
                auto* peripheral = pxaDmaPrvPeripheral(dma, channel, ch->SAR, true);
                if (peripheral && peripheral->endOfChain) peripheral->endOfChain(peripheral->context);
            } else {
                pxaDmaPrvChannelDescrFetch(dma, ch);
            }
            return true;
        }
    }
    if (!(ch->CR & 0x1fff)) pxaDmaPrvChannelCheckForEnd(dma, channel);
    return true;
}

static bool pxaDmaPrvChannelDoBurst(
    struct PxaDma* dma, uint_fast8_t channel)  // return true if irq need updating after what we did
{
    struct PxaDmaChannel* ch = &dma->channels[channel];
    const uint32_t width = (ch->CR >> 14) & 3;
    const bool quickCaptureFifo =
        ch->SAR == 0x50000028 || ch->SAR == 0x50000030 || ch->SAR == 0x50000038;
    // WIDTH=0 is the documented memory-to-memory/internal-bus mode.  For
    // memory, select naturally aligned pieces and handle a trailing byte count.
    // Quick Capture FIFO accesses must remain word-sized.
    uint32_t each = width ? 1u << (width - 1) : (quickCaptureFifo ? 4u : 0u);
    uint32_t num = 4 << ((ch->CR >> 16) & 3);
    auto* sourcePeripheral = (ch->CR & 0x20000000u)
                                 ? pxaDmaPrvPeripheral(dma, channel, ch->SAR, true) : nullptr;
    auto* targetPeripheral = (ch->CR & 0x10000000u)
                                 ? pxaDmaPrvPeripheral(dma, channel, ch->TAR, false) : nullptr;

    // we never transfer more than there is left
    if (num > (ch->CR & 0x1fff)) num = ch->CR & 0x1fff;

    if (each && num % each && !sourcePeripheral && !targetPeripheral) {

        fprintf(stderr, "cannot xfer %u bytes using %u-byte piece. Halting\n", (unsigned)num,
                (unsigned)each);
        ch->CSR |= 1;
        pxaDmaPrvChannelStop(dma, ch);
        return true;
    }

    // fprintf(stderr, "dma ch %u burst, %u bytes left before it\n", channel, ch->CR & 0x1fff);

    while (num) {
        uint32_t src = ch->SAR;
        uint32_t dst = ch->TAR;
        uint32_t t = 0;
        uint32_t transferSize = each;
        bool endOfReceive = false;
        if (transferSize > num) transferSize = num;
        if (!transferSize) {
            if (num >= 4 && !((src | dst) & 3))
                transferSize = 4;
            else if (num >= 2 && !((src | dst) & 1))
                transferSize = 2;
            else
                transferSize = 1;
        }

        uint32_t validBytes = transferSize;
        bool ok;
        if (sourcePeripheral) {
            ok = sourcePeripheral->read(sourcePeripheral->context, transferSize, &t,
                                        &validBytes, &endOfReceive);
            if (ok && validBytes > transferSize) ok = false;
            if (ok && validBytes) ok = pxaDmaPrvWriteBytes(dma, dst, validBytes, t);
        } else if (targetPeripheral) {
            ok = pxaDmaPrvReadBytes(dma, src, transferSize, t) &&
                 targetPeripheral->write(targetPeripheral->context, t, transferSize);
        } else if (!(ch->CR & 0x30000000u)) {
            ok = pxaDmaPrvReadBytes(dma, src, transferSize, t) &&
                 pxaDmaPrvWriteBytes(dma, dst, transferSize, t);
        } else {
            ok = memAccess(dma->mem, src, transferSize, false, &t) &&
                 memAccess(dma->mem, dst, transferSize, true, &t);
        }
        if (!ok) {
            fprintf(stderr, "DMA xfer bus error\n");
            dma->channels[channel].CSR |= 1;  // signl bus error, not running
            pxaDmaPrvChannelStop(dma, ch);
            return true;
        }

        if (validBytes == 0) {
            // SSP can signal end-of-receive after its FIFO has already drained.
            if (endOfReceive) return pxaDmaPrvHandleEndOfReceive(dma, channel);
            break;
        }
        if (ch->CR & 0x80000000ul) ch->SAR += validBytes;
        if (ch->CR & 0x40000000ul) ch->TAR += validBytes;
        ch->CR -= validBytes;
        num -= validBytes;
        if (endOfReceive) return pxaDmaPrvHandleEndOfReceive(dma, channel);
    }

    // check for end
    return pxaDmaPrvChannelCheckForEnd(dma, channel);
}

static void pxaDmaPrvChannelActIfNeeded(struct PxaDma* dma, uint_fast8_t channel) {
    bool irqUpdate = false, doWork = false, justOne = true;
    struct PxaDmaChannel* ch = &dma->channels[channel];

    if (!pxaDmaPrvChannelRunning(dma, ch))  // stopped? not much to do...
        return;

    // Empty and compare descriptors do not wait for a peripheral request.
    // Bound chains of such descriptors just like data bursts.
    unsigned descriptorsRemaining = 256;
    while (descriptorsRemaining-- && pxaDmaPrvChannelRunning(dma, ch) &&
           ((ch->CR & 0x02000000u) || !(ch->CR & 0x1fff))) {
        if (pxaDmaPrvChannelCheckForEnd(dma, channel)) irqUpdate = true;
    }

    // CSR.8 might change from above call, so this cannot be removed despite the earlier check

    if (pxaDmaPrvChannelRunning(dma, ch) && !(ch->CR & 0x02000000u) &&
        (ch->CR & 0x1fff)) {  // if we are running, get working...

        // check for work
        if (ch->CSR & 0x100)  // request?
            doWork = true;

        if (!(ch->CR & 0x30000000ul)) {  // no flow control?

            doWork = true;
            justOne = false;  // do it all
        }

        if (doWork) {
            // A descriptor chain may intentionally form a ring.  Bound the work
            // per scheduler invocation so it cannot monopolize the emulator.
            unsigned burstsRemaining = 256;
            do {
                if (pxaDmaPrvChannelDoBurst(dma, channel)) irqUpdate = true;

            } while (--burstsRemaining && (ch->CR & 0x1fff) && !(ch->CR & 0x02000000u) && !justOne &&
                     pxaDmaPrvChannelRunning(dma, ch));
        }
    }

    if (irqUpdate) pxaDmaPrvChannelIrqRecalc(dma, channel);
}

static void pxaDmaPrvChannelMaybeStart(struct PxaDma* dma, struct PxaDmaChannel* ch,
                                       uint32_t prevCsrVal) {
    if (pxaDmaPrvChannelRunning(dma, ch) && !pxaDmaPrvChannelRunningByCsrVal(prevCsrVal)) {
        // fprintf(stderr, "channel %u started\n", (unsigned)(ch - dma->channels));

        dma->reschedule.rescheduleCb(dma->reschedule.ctx, RESCHEDULE_TASK_DMA);

        // REQPEND reflects the peripheral's level-sensitive request. Keep it
        // asserted when a stopped channel is restarted so an already-active
        // request can immediately service the new descriptor.
        if (!(ch->CSR & 0x40000000ul)) {  // not no-fetch mode

            ch->CR &= ~0x1fff;  // so we fatch descr on first request

            pxaDmaPrvChannelDescrFetch(dma, ch);
        }
        if (pxaDmaPrvChannelRunning(dma, ch)) {
            auto* peripheral = (ch->CR & 0x20000000u)
                                   ? pxaDmaPrvPeripheral(dma, ch - dma->channels, ch->SAR, true)
                                   : nullptr;
            if (peripheral && peripheral->start) peripheral->start(peripheral->context);
        }
    }
}

static bool pxaDmaPrvChannelRegWrite(struct PxaDma* dma, uint_fast8_t channel, uint_fast8_t reg,
                                     uint32_t val) {
    struct PxaDmaChannel* ch = &dma->channels[channel];
    bool checkForStart = false, maybeStart = false;
    uint32_t prevCsr = ch->CSR;

    if (reg == REG_DAR) {
        // fprintf(stderr, "DAR[%d] set to 0x%08x\n", channel, val);
        ch->DAR = val;

        // only in descr fetch mode
        if (val && !(ch->CSR & 0x40000000ul)) maybeStart = true;
    } else if (reg == REG_SAR) {
        if (ch->CSR & 0x40000000ul) checkForStart = true;
        ch->dsAddrWriten = true;
        ch->SAR = val & ((dma->dalgn & (1u << channel)) ? ~0u : ~0x03u);
    } else if (reg == REG_TAR) {
        if (ch->CSR & 0x40000000ul) checkForStart = true;
        ch->dtAddrWriten = true;
        ch->TAR = val & ((dma->dalgn & (1u << channel)) ? ~0u : ~0x03u);
    } else if (reg == REG_CR) {
        if (ch->CSR & 0x40000000ul) checkForStart = true;
        ch->dcmdAddrWritten = true;
        ch->CR = val;
    } else {  // CSR

        uint32_t newVal = ((prevCsr & 0x0000031ful) | (val & 0xfcc00400ul)) & ~(val & 0x00000217ul);

        if (val & 0x02000000ul)
            newVal |= 0x0400;
        else if (val & 0x01000000ul)
            newVal &= ~0x0400;

        if (newVal & 0x00400000ul)  // MaskRun
            newVal = (newVal & ~0x80000000ul) | (prevCsr & 0x80000000ul);

        // fprintf(stderr, "csr %u write 0x%08x->0x%08x (via write of 0x%08x) \n", channel, prevCsr,
        // newVal, val);

        ch->CSR = newVal;

        // STOPSTATE is read-only in hardware. Setting RUN transitions a stopped
        // channel out of STOPSTATE, including the normal sequence where DDADR
        // is programmed before DCSR.RUN.
        if ((ch->CSR & 0x80000000ul) &&
            ((ch->CSR & 0x40000000ul) || ch->DAR != 0))
            ch->CSR &= ~0x08;

        pxaDmaPrvChannelMaybeStart(dma, &dma->channels[channel], prevCsr);

        if (!(newVal & 0x80000000ul) && (prevCsr & 0x80000000ul)) {  // just stopped

            // fprintf(stderr, "channel %u stopped\n", channel);
            pxaDmaPrvChannelStop(dma, ch);
        }

        pxaDmaPrvChannelIrqRecalc(dma, channel);

        // fprintf(stderr, "dma->DINT is now 0x%08x\n", dma->DINT);
    }

    if (checkForStart && ch->dsAddrWriten && ch->dtAddrWriten && ch->dcmdAddrWritten)
        maybeStart = true;

    if (maybeStart) {
        ch->CSR &= ~0x08;
        // fprintf(stderr, "maybe start 0x%08x -> 0x%08x\n", prevCsr, ch->CSR);
        pxaDmaPrvChannelMaybeStart(dma, ch, prevCsr);
    }

    return true;
}

static bool pxaDmaPrvChannelRegRead(struct PxaDma* dma, uint_fast8_t channel, uint_fast8_t reg,
                                    uint32_t* retP) {
    switch (reg) {
        case REG_DAR:
            *retP = dma->channels[channel].DAR;
            break;

        case REG_SAR:
            *retP = dma->channels[channel].SAR;
            break;

        case REG_TAR:
            *retP = dma->channels[channel].TAR;
            break;

        case REG_CR:
            *retP = dma->channels[channel].CR;
            break;

        case REG_CSR:
            *retP = dma->channels[channel].CSR;
            break;

        default:
            return false;
    }

    return true;
}

void pxaDmaExternalReq(struct PxaDma* dma, uint_fast8_t chNum, bool requested) {
    if (chNum >= sizeof(dma->CMR)) return;

    dma->requests[chNum] = requested;
    const uint8_t cfg = dma->CMR[chNum];
    if (cfg & 0x80) pxaDmaPrvRequestRecalc(dma, cfg & 0x1f);
}

void pxaDmaSetPeripheral(struct PxaDma* dma, uint_fast8_t request,
                         const struct PxaDmaPeripheral& peripheral) {
    if (request < sizeof(dma->CMR)) dma->peripherals[request] = peripheral;
}

void pxaDmaPeriodic(struct PxaDma* dma) {
    uint32_t i;

    for (i = 0; i < 32; i++) pxaDmaPrvChannelActIfNeeded(dma, i);
}

static bool pxaDmaPrvMemAccessF(void* userData, uint32_t pa, uint_fast8_t size, bool write,
                                void* buf) {
    struct PxaDma* dma = (struct PxaDma*)userData;
    uint_fast8_t reg, set;
    uint32_t val = 0;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    pa = (pa - PXA_DMA_BASE) >> 2;

    if (write) {
        val = *(uint32_t*)buf;

        switch (pa >> 6) {  // weird, but quick way to avoid repeated if-then-elses. this is faster
            case 0:
                if (pa == 0x28) {
                    dma->dalgn = val;
                    break;
                } else if (pa == 0x29) {
                    dma->dpcsr = val & 0x80000000u;
                    break;
                } else if (pa == 0x3c) {
                    // no part of DINT is writeable but it MUST accept writes
                    break;
                }

                if (pa >= 32) return false;

                reg = REG_CSR;
                set = pa;
                if (!pxaDmaPrvChannelRegWrite(dma, set, reg, val)) return false;
                break;

            case 18:
                pa -= 64;  // PXA27x camera ROM uses the 0x1200 mirror
                // fallthrough
            case 17:
                pa -= 1088;
                pa += 128;
                // fallthrough
            case 1:
                pa -= 64;
                if (pa >= 75) return false;
                {
                const uint8_t oldMapping = dma->CMR[pa];
                dma->CMR[pa] = val;
                if (oldMapping & 0x80) pxaDmaPrvRequestRecalc(dma, oldMapping & 0x1f);
                if (val & 0x80) pxaDmaPrvRequestRecalc(dma, val & 0x1f);
                }
                break;

            case 2:
            case 3:
                pa -= 128;
                set = pa >> 2;
                reg = pa & 3;
                if (set >= 32) return false;
                if (!pxaDmaPrvChannelRegWrite(dma, set, reg, val)) return false;
                break;

            default:
                return false;
        }
    } else {
        switch (pa >> 6) {  // weird, but quick way to avoide repeated if-then-elses. this is faster
            case 0:
                if (pa == 0x28) {
                    val = dma->dalgn;
                    break;
                } else if (pa == 0x29) {
                    val = dma->dpcsr;
                    break;
                } else if (pa == 0x3c) {
                    val = dma->DINT;
                    break;
                }

                if (pa >= 32) return false;

                reg = REG_CSR;
                set = pa;
                if (!pxaDmaPrvChannelRegRead(dma, set, reg, &val)) return false;
                break;

            case 18:
                pa -= 64;  // PXA27x camera ROM uses the 0x1200 mirror
                // fallthrough
            case 17:
                pa -= 1088;
                pa += 128;
                // fallthrough
            case 1:
                pa -= 64;
                if (pa >= 75) return false;

                val = dma->CMR[pa];
                break;

            case 2:
            case 3:
                pa -= 128;
                set = pa >> 2;
                reg = pa & 3;
                if (set >= 32) return false;
                if (!pxaDmaPrvChannelRegRead(dma, set, reg, &val)) return false;
                break;

            default:
                return false;
        }

        *(uint32_t*)buf = val;
    }

    return true;
}

struct PxaDma* pxaDmaInit(struct ArmMem* physMem, struct Reschedule reschedule, struct PxaIc* ic) {
    struct PxaDma* dma = (struct PxaDma*)malloc(sizeof(*dma));
    uint_fast8_t i;

    if (!dma) ERR("cannot alloc DMA");

    memset(dma, 0, sizeof(*dma));
    dma->ic = ic;
    dma->reschedule = reschedule;
    dma->mem = physMem;
    dma->dpcsr = 0x80000000u;  // BrgSplit is set after reset; BrgBusy is clear.

    for (i = 0; i < 32; i++) dma->channels[i].CSR = 8;  // stopped or uninitialized

    if (!memRegionAdd(physMem, PXA_DMA_BASE, PXA_DMA_SIZE, pxaDmaPrvMemAccessF, dma))
        ERR("cannot add DMA to MEM\n");

    return dma;
}

bool pxaDmaTaskRequired(struct PxaDma* dma) {
    for (int i = 0; i < 32; i++) {
        if (pxaDmaPrvChannelRunning(dma, dma->channels + i)) return true;
    }

    return false;
}

template <typename T>
void pxaDmaSave(PxaDma* dma, T& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::pxaDma, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    dma->DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void pxaDmaLoad(PxaDma* dma, T& loader) {
    uint32_t version;
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaDma, SAVESTATE_VERSION, "pxaDma", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    dma->DoSaveLoad(helper, version);
    if (version == 0) {
        // Older snapshots retained only the mapped channel's REQPEND bit.
        // Reconstruct the best available line state until each peripheral
        // next updates its request.
        for (size_t i = 0; i < sizeof(dma->CMR); ++i) {
            const uint8_t mapping = dma->CMR[i];
            dma->requests[i] = (mapping & 0x80) && (dma->channels[mapping & 0x1f].CSR & 0x100);
        }
    }
}

template void pxaDmaSave<Savestate<ChunkType>>(PxaDma* dma, Savestate<ChunkType>& savestate);
template void pxaDmaSave<SavestateProbe<ChunkType>>(PxaDma* dma,
                                                    SavestateProbe<ChunkType>& savestate);
template void pxaDmaLoad<SavestateLoader<ChunkType>>(PxaDma* dma,
                                                     SavestateLoader<ChunkType>& loader);
