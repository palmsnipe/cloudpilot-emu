//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_AC97.h"

#include <stdlib.h>
#include <string.h>

#include "cputil.h"
#include "mem.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "savestate/savestateAll.h"

#define PXA_AC97_BASE 0x40500000UL
#define PXA_AC97_SIZE 0x00010000UL

#define SAVESTATE_VERSION 0

struct AC97Fifo {
    struct PxaAC97 *controller;  // wiring, not guest state
    uint8_t readPtr;
    uint8_t numItems;
    uint8_t dmaChannelNum;
    uint8_t isRxFifo;
    uint32_t data[16];

    uint8_t *icr, *isr;

    template <typename T>
    void DoSaveLoad(T &chunkHelper) {
        chunkHelper.Do(typename T::Pack8() << readPtr << numItems)
            .DoBuffer32(data, sizeof(data) >> 2);
    }
};

struct Ac97CodecStruct {
    Ac97CodecRegR regR;
    Ac97CodecRegW regW;
    Ac97CodecFifoR fifoR;
    Ac97CodecFifoW fifoW;
    void *userData;
    uint8_t syncReadBudget;
    uint16_t prevReadVal;

    struct AC97Fifo txFifo;
    struct AC97Fifo rxFifo;

    template <typename T>
    void DoSaveLoad(T &chunkHelper) {
        chunkHelper.Do16(prevReadVal);

        txFifo.DoSaveLoad(chunkHelper);
        rxFifo.DoSaveLoad(chunkHelper);
    }
};

struct PxaAC97 {
    struct PxaDma *dma;
    struct PxaIc *ic;

    uint8_t pocr, picr, mccr, posr, pisr, mcsr, car, mocr, mosr, micr, misr;
    uint32_t gcr, gsr, pcdr;

    // prmary audio is PCM
    // secondary is mic
    // primary modem is modem
    struct Ac97CodecStruct primaryAudio, secondaryAudio, primaryModem, secondaryModem;

    template <typename T>
    void DoSaveLoad(T &chunkHelper) {
        chunkHelper.Do(typename T::Pack8() << pocr << picr << mccr << posr)
            .Do(typename T::Pack8() << pisr << mcsr << car << mocr)
            .Do(typename T::Pack8() << mosr << micr << misr)
            .Do32(gcr)
            .Do32(gsr)
            .Do32(pcdr);

        primaryAudio.DoSaveLoad(chunkHelper);
        secondaryAudio.DoSaveLoad(chunkHelper);
        primaryModem.DoSaveLoad(chunkHelper);
        secondaryModem.DoSaveLoad(chunkHelper);
    }
};

static void pxaAC97prvIrqUpdate(struct PxaAC97 *ac97) {
    // GSR reports raw FIFO status independently of the local interrupt masks.
    ac97->gsr &= ~0xe6u;
    if (ac97->mcsr & 0x1c) ac97->gsr |= 0x80;
    if (ac97->posr & 0x14) ac97->gsr |= 0x40;
    if (ac97->pisr & 0x1c) ac97->gsr |= 0x20;
    if (ac97->mosr & 0x14) ac97->gsr |= 0x04;
    if (ac97->misr & 0x1c) ac97->gsr |= 0x02;

    // Receive EOC has no separate enable bit (PXA27x table 13-9).
    bool irq = (ac97->pisr | ac97->mcsr | ac97->misr) & 8;

    irq = irq || !!(ac97->posr & (ac97->pocr << 1) & 0x14);
    irq = irq || !!(ac97->pisr & (ac97->picr << 1) & 0x14);
    irq = irq || !!(ac97->mcsr & (ac97->mccr << 1) & 0x14);
    irq = irq || !!(ac97->mosr & (ac97->mocr << 1) & 0x14);
    irq = irq || !!(ac97->misr & (ac97->micr << 1) & 0x14);

    irq = irq || (ac97->gcr & ac97->gsr & 0x300);
    irq = irq || (ac97->gcr & ac97->gsr & 0x000c0000ul);

    pxaIcInt(ac97->ic, PXA_I_AC97, irq);
}

static void pxaAC97PrvFifoDmaUpdate(struct PxaAC97 *ac97, struct AC97Fifo *fifo) {
    bool fifoReadyForRead = fifo->isRxFifo ? (fifo->numItems >= 8) : (fifo->numItems < 8);

    if (fifoReadyForRead)
        *fifo->isr |= 4;
    else
        *fifo->isr &= ~4;

    if (fifo->dmaChannelNum)
        pxaDmaExternalReq(ac97->dma, fifo->dmaChannelNum,
                          !(ac97->gcr & 0x01000000u) && fifoReadyForRead);

    // FIFO service/error bits contribute to the AC97 interrupt line. Recompute
    // it whenever the FIFO state changes so a cleared first touch transaction
    // cannot leave the controller IRQ latched across later pen strokes.
    pxaAC97prvIrqUpdate(ac97);
}

static void pxaAC97PrvUpdateFifos(struct PxaAC97 *ac97) {
    pxaAC97PrvFifoDmaUpdate(ac97, &ac97->primaryAudio.txFifo);
    pxaAC97PrvFifoDmaUpdate(ac97, &ac97->primaryAudio.rxFifo);
    pxaAC97PrvFifoDmaUpdate(ac97, &ac97->secondaryAudio.rxFifo);
    pxaAC97PrvFifoDmaUpdate(ac97, &ac97->primaryModem.txFifo);
    pxaAC97PrvFifoDmaUpdate(ac97, &ac97->primaryModem.rxFifo);
}

static void pxaAC97PrvClearReceiveStatus(uint8_t &status, uint32_t value) {
    status &= ~(value & 0x10);  // FIFO error is W1C.
    // EOC requires a dedicated write; clearing FIFOE at the same time must
    // leave EOC latched (tables 13-13, 13-17 and 13-21).
    if (value == 8) status &= ~8;
}

static bool pxaAC97PrvFifoAdd(struct PxaAC97 *ac97, struct AC97Fifo *fifo, uint32_t val) {
    uint32_t ptr, cap = sizeof(fifo->data) / sizeof(*fifo->data);
    bool ret = false;

    if (fifo->numItems == cap)
        *fifo->isr |= 0x10;  // full
    else {
        ret = true;

        ptr = (fifo->readPtr + fifo->numItems++) % cap;
        fifo->data[ptr] = val;
    }

    pxaAC97PrvFifoDmaUpdate(ac97, fifo);

    return ret;
}

static bool pxaAC97PrvFifoGet(struct PxaAC97 *ac97, struct AC97Fifo *fifo, uint32_t *valP) {
    uint32_t cap = sizeof(fifo->data) / sizeof(*fifo->data);
    bool ret = false;

    if (!fifo->numItems) {
        if (valP) *valP = 0;

        *fifo->isr |= 0x10;  // empty
    } else {
        if (valP) *valP = fifo->data[fifo->readPtr];

        if (++fifo->readPtr == cap) fifo->readPtr = 0;

        fifo->numItems--;

        ret = true;
    }

    pxaAC97PrvFifoDmaUpdate(ac97, fifo);

    return ret;
}

static bool pxaAC97PrvDmaRead(void *context, uint32_t maxBytes, uint32_t *value,
                               uint32_t *validBytes, bool *endOfReceive) {
    auto *fifo = static_cast<AC97Fifo *>(context);
    // AC97 uses word-wide FIFO bus transactions, one 32-byte service burst.
    if (maxBytes != 4) return false;
    *endOfReceive = false;
    *validBytes = pxaAC97PrvFifoGet(fifo->controller, fifo, value) ? 4 : 0;
    return true;
}

static void pxaAC97PrvDmaEndOfChain(void *context) {
    auto *fifo = static_cast<AC97Fifo *>(context);
    if (fifo->numItems) *fifo->isr |= 8;
    pxaAC97prvIrqUpdate(fifo->controller);
}

static bool pxaAC97PrvFifoW(struct PxaAC97 *ac97, struct Ac97CodecStruct *codec, uint32_t val) {
    (void)pxaAC97PrvFifoAdd(ac97, &codec->txFifo, val);
    return true;
}

static bool pxaAC97PrvFifoR(struct PxaAC97 *ac97, struct Ac97CodecStruct *codec, uint32_t *valP) {
    // AC-Link codecs produce their input slots continuously. If the emulated
    // controller FIFO has just been drained, ask the codec for the current
    // slot instead of fabricating an empty zero sample.
    if (!codec->rxFifo.numItems && codec->syncReadBudget && codec->fifoR &&
        codec->fifoR(codec->userData, valP)) {
        codec->syncReadBudget--;
        pxaAC97PrvFifoDmaUpdate(ac97, &codec->rxFifo);
        return true;
    }

    // Empty/full FIFO conditions are reported in the status register; they are
    // not external bus aborts. An empty read returns zero and sets the error bit.
    (void)pxaAC97PrvFifoGet(ac97, &codec->rxFifo, valP);
    return true;
}

static bool pxaAC97PrvPcmFifoW(struct PxaAC97 *ac97, uint32_t val) {
    return pxaAC97PrvFifoW(ac97, &ac97->primaryAudio, val);
}

static bool pxaAC97PrvPcmFifoR(struct PxaAC97 *ac97, uint32_t *valP) {
    return pxaAC97PrvFifoR(ac97, &ac97->primaryAudio, valP);
}

static bool pxaAC97PrvMicFifoR(struct PxaAC97 *ac97, uint32_t *valP) {
    return pxaAC97PrvFifoR(ac97, &ac97->secondaryAudio, valP);
}

static bool pxaAC97PrvModemFifoW(struct PxaAC97 *ac97, uint32_t val) {
    return pxaAC97PrvFifoW(ac97, &ac97->primaryModem, val);
}

static bool pxaAC97PrvModemFifoR(struct PxaAC97 *ac97, uint32_t *valP) {
    return pxaAC97PrvFifoR(ac97, &ac97->primaryModem, valP);
}

static bool pxaAC97PrvMemAccessF(void *userData, uint32_t pa, uint_fast8_t size, bool write,
                                 void *buf) {
    struct PxaAC97 *ac97 = (struct PxaAC97 *)userData;
    struct Ac97CodecStruct *cd = NULL;
    uint32_t val = 0;

    pa -= PXA_AC97_BASE;

    if (size != 4 && size != 2) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    pa >>= 2;

    if (write) val = (size == 2) ? *(uint16_t *)buf : *(uint32_t *)buf;

    switch (pa) {
        case 0:
            if (write) {
                ac97->pocr = val & 0x0e;
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->pocr;
            break;

        case 1:
            if (write) {
                ac97->picr = val & 0x0a;
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->picr;
            break;

        case 2:
            if (write) {
                ac97->mccr = val & 0x0a;
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->mccr;
            break;

        case 3:
            if (write) {
                ac97->gcr = val & 0x010c033ful;
                ac97->gsr = (ac97->gsr & ~8ul) | (val & 8);  // set shut off status
                pxaAC97PrvUpdateFifos(ac97);
            } else
                val = ac97->gcr;
            break;

        case 4:
            if (write) {
                ac97->posr &= ~(val & 0x10);
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->posr;
            break;

        case 5:
            if (write) {
                pxaAC97PrvClearReceiveStatus(ac97->pisr, val);
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->pisr;
            break;

        case 6:
            if (write) {
                pxaAC97PrvClearReceiveStatus(ac97->mcsr, val);
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->mcsr;
            break;

        case 7:
            if (write) {
                ac97->gsr &= ~(val & 0x000c8c01ul);
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->gsr;
            break;

        case 8:
            if (write)
                ac97->car &= 0xfffffffeul | (val & 1);
            else if (ac97->car)
                val = 1;
            else {
                val = 0;
                ac97->car = 1;
            }
            break;

        case 16:
            if (write)
                return pxaAC97PrvPcmFifoW(ac97, val);
            else
                pxaAC97PrvPcmFifoR(ac97, &val);
            break;

        case 24:
            if (write)
                return false;
            else
                pxaAC97PrvMicFifoR(ac97, &val);
            break;

        case 64:
            if (write) {
                ac97->mocr = val & 0x0a;
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->mocr;
            break;

        case 66:
            if (write) {
                ac97->micr = val & 0x0a;
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->micr;
            break;

        case 68:
            if (write) {
                ac97->mosr &= ~(val & 0x10);
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->mosr;
            break;

        case 70:
            if (write) {
                pxaAC97PrvClearReceiveStatus(ac97->misr, val);
                pxaAC97prvIrqUpdate(ac97);
            } else
                val = ac97->misr;
            break;

        case 80:
            if (write)
                return pxaAC97PrvModemFifoW(ac97, val);
            else
                pxaAC97PrvModemFifoR(ac97, &val);
            break;
    }
    if (pa >= 0x080 && pa < 0x0c0)
        cd = &ac97->primaryAudio;
    else if (pa >= 0x0c0 && pa < 0x100)
        cd = &ac97->secondaryAudio;
    else if (pa >= 0x0100 && pa < 0x140)
        cd = &ac97->primaryModem;
    else if (pa >= 0x0140 && pa < 0x180)
        cd = &ac97->secondaryModem;

    if (cd) {
        uint16_t readVal = cd->prevReadVal;
        pa &= 0x3f;
        pa *= 2;

        if (write && cd->regW && cd->regW(cd->userData, pa, val))
            ac97->gsr |= 0x00080000ul;
        else if (!write && cd->regR && cd->regR(cd->userData, pa, &cd->prevReadVal)) {
            ac97->gsr |= 0x00040000ul;
            if (cd == &ac97->primaryAudio && pa == 0x7a) readVal = cd->prevReadVal;
        }

        ac97->car = 0;
        val = readVal;

        pxaAC97prvIrqUpdate(ac97);
    }

    if (!write) {
        if (size == 2)
            *(uint16_t *)buf = val;
        else
            *(uint32_t *)buf = val;
    }

    return true;
}

struct PxaAC97 *pxaAC97Init(struct ArmMem *physMem, struct PxaIc *ic, struct PxaDma *dma) {
    struct PxaAC97 *ac97 = (struct PxaAC97 *)malloc(sizeof(*ac97));

    if (!ac97) ERR("cannot alloc AC97");

    memset(ac97, 0, sizeof(*ac97));

    ac97->ic = ic;
    ac97->dma = dma;
    ac97->gsr = 0x100;  // primary codec is ready

    ac97->primaryAudio.txFifo.dmaChannelNum = DMA_CMR_AC97_AUDIO_TX;
    ac97->primaryAudio.txFifo.icr = &ac97->pocr;
    ac97->primaryAudio.txFifo.isr = &ac97->posr;

    ac97->primaryAudio.rxFifo.dmaChannelNum = DMA_CMR_AC97_AUDIO_RX;
    ac97->primaryAudio.rxFifo.isRxFifo = true;
    ac97->primaryAudio.rxFifo.icr = &ac97->picr;
    ac97->primaryAudio.rxFifo.isr = &ac97->pisr;

    // for easiness we treat mic as a secondary codec in our data structures
    ac97->secondaryAudio.rxFifo.dmaChannelNum = DMA_CMR_AC97_MIC;
    ac97->secondaryAudio.rxFifo.isRxFifo = true;
    ac97->secondaryAudio.rxFifo.icr = &ac97->mccr;
    ac97->secondaryAudio.rxFifo.isr = &ac97->mcsr;

    ac97->primaryModem.txFifo.dmaChannelNum = DMA_CMR_AC97_MODEM_TX;
    ac97->primaryModem.txFifo.icr = &ac97->mocr;
    ac97->primaryModem.txFifo.isr = &ac97->mosr;

    ac97->primaryModem.rxFifo.dmaChannelNum = DMA_CMR_AC97_MODEM_RX;
    ac97->primaryModem.rxFifo.isRxFifo = true;
    ac97->primaryModem.rxFifo.icr = &ac97->micr;
    ac97->primaryModem.rxFifo.isr = &ac97->misr;

    const struct { AC97Fifo *fifo; uint32_t address; } receivePorts[] = {
        {&ac97->primaryAudio.rxFifo, PXA_AC97_BASE + 0x40},
        {&ac97->secondaryAudio.rxFifo, PXA_AC97_BASE + 0x60},
        {&ac97->primaryModem.rxFifo, PXA_AC97_BASE + 0x140},
    };
    for (const auto &port : receivePorts) {
        port.fifo->controller = ac97;
        pxaDmaSetPeripheral(dma, port.fifo->dmaChannelNum,
                            {port.address, port.fifo, pxaAC97PrvDmaRead, nullptr,
                             pxaAC97PrvDmaEndOfChain, nullptr});
    }

    if (!memRegionAdd(physMem, PXA_AC97_BASE, PXA_AC97_SIZE, pxaAC97PrvMemAccessF, ac97))
        ERR("cannot add AC97 to MEM\n");

    return ac97;
}

void pxaAC97Periodic(struct PxaAC97 *ac97) {
    // nothing - codecs do their own work getting data to and from us :)
}

static struct Ac97CodecStruct *pxaAC97prvCodecPtrGet(struct PxaAC97 *ac97, enum Ac97Codec which) {
    switch (which) {
        case Ac97PrimaryAudio:
            return &ac97->primaryAudio;

        case Ac97SecondaryAudio:
            return &ac97->secondaryAudio;

        case Ac97PrimaryModem:
            return &ac97->primaryModem;

        case Ac97SecondaryModem:
            return &ac97->secondaryModem;

        default:
            return NULL;
    }
}

void pxaAC97clientAdd(struct PxaAC97 *ac97, enum Ac97Codec which, Ac97CodecRegR regR,
                      Ac97CodecRegW regW, void *userData) {
    struct Ac97CodecStruct *cd = pxaAC97prvCodecPtrGet(ac97, which);

    cd->regR = regR;
    cd->regW = regW;
    cd->userData = userData;
}

void pxaAC97clientSetFifoCallbacks(struct PxaAC97 *ac97, enum Ac97Codec which,
                                  Ac97CodecFifoR fifoR, Ac97CodecFifoW fifoW) {
    struct Ac97CodecStruct *cd = pxaAC97prvCodecPtrGet(ac97, which);

    cd->fifoR = fifoR;
    cd->fifoW = fifoW;
    cd->syncReadBudget = 16;
}

bool pxaAC97clientClientWantData(struct PxaAC97 *ac97, enum Ac97Codec which, uint32_t *dataPtr) {
    struct Ac97CodecStruct *cd = pxaAC97prvCodecPtrGet(ac97, which);

    (void)pxaAC97PrvFifoGet(ac97, &cd->txFifo, dataPtr);

    // they still get data, just last valid data. not fresh new data
    return true;
}

void pxaAC97clientClientHaveData(struct PxaAC97 *ac97, enum Ac97Codec which, uint32_t data) {
    struct Ac97CodecStruct *cd = pxaAC97prvCodecPtrGet(ac97, which);

    cd->syncReadBudget = 16;
    (void)pxaAC97PrvFifoAdd(ac97, &cd->rxFifo, data);
}

template <typename T>
void pxaAC97Save(struct PxaAC97 *ac97, T &savestate) {
    auto chunk = savestate.GetChunk(ChunkType::pxaAc97, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    ac97->DoSaveLoad(helper);
}

template <typename T>
void pxaAC97Load(struct PxaAC97 *ac97, T &loader) {
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaAc97, SAVESTATE_VERSION, "pxa ac97");
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    ac97->DoSaveLoad(helper);
    pxaAC97PrvUpdateFifos(ac97);
}

template void pxaAC97Save<Savestate<ChunkType>>(PxaAC97 *ac97, Savestate<ChunkType> &savestate);
template void pxaAC97Save<SavestateProbe<ChunkType>>(PxaAC97 *ac97,
                                                     SavestateProbe<ChunkType> &savestate);
template void pxaAC97Load<SavestateLoader<ChunkType>>(PxaAC97 *ac97,
                                                      SavestateLoader<ChunkType> &loader);
