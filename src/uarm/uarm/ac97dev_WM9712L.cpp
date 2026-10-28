//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "ac97dev_WM9712L.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>

#include "audio_queue.h"
#include "cputil.h"
#include "palm_wave.h"
#include "savestate/savestateAll.h"

#define SAVESTATE_VERSION 4
#define HOST_MIC_SAMPLE_RATE 44100
#define PCM_PERIODIC_RATE 44300

enum WM9712REG {
    RESET = 0x00,
    OUT2VOL = 0x02,
    HPVOL = 0x04,
    MONOOUTVOL = 0x06,
    DACTONECTL = 0x06,
    PCBEEPIN = 0x08,
    PHONEVOL = 0x0a,
    MICVOL = 0x0e,
    LENEINVOL = 0x10,
    AUDAC = 0x12,
    SIDETONEVOL = 0x14,
    OUT3VOL = 0x16,
    DACVOL = 0x18,
    RECSEL = 0x1a,
    RECGAIN = 0x1c,
    GENPURPOSE = 0x20,
    DEC3DCTL = 0x22,
    PDOWN1 = 0x24,
    PDOWN2 = 0x26,
    EXTDAUDIOID = 0x28,
    EXTDAUDIOCTL = 0x2a,
    DACRATE = 0x2c,
    AUXDACRATE = 0x2e,
    ADCRATE = 0x32,
    SPDIFCLT = 0x3a,
    GPIOCFG = 0x4c,
    GPIOPOLTYP = 0x4e,
    GPIOSTICKY = 0x50,
    GPIOWAKE = 0x52,
    GPIOSTA = 0x54,
    GPIOSHARE = 0x56,
    ADDFUNC1 = 0x58,
    VENDORTEST = 0x5a,
    ADDFUNC2 = 0x5c,
    ALCCTL = 0x60,
    ALCNOISEGATE = 0x62,
    AUXDACINOUTCTL = 0x64,
    DIGI1 = 0x76,
    DIGI2 = 0x78,
    DIGI_RES = 0x7a,
    VID1 = 0x7c,
    VID2 = 0x7e,
};

enum WM9712LsampleIdx {
    WM9712LsampleIdxNone = 0,
    WM9712LsampleIdxX,
    WM9712LsampleIdxY,
    WM9712LsampleIdxPressure,
    WM9712LsampleIdxAux1,
    WM9712LsampleIdxAux2,
    WM9712LsampleIdxBmon,
    WM9712LsampleIdxAux3,
};

struct WM9712L {
    struct PxaGpio *gpio;
    struct PxaAC97 *ac97;
    int8_t penDownPin;

    uint16_t digiRegs[3];
    uint16_t addFunc1, vendorTest, addFunc2, alcCtl, alcNoiseGate, pdown1, pdown2, extdCtl,
        recSel;

    // gpio
    uint16_t gpioCfg, gpioPolTyp, gpioSticky, gpioWake, gpioStatus, gpioSharing;

    // rates
    uint16_t dacRate, auxDacRate, adcRate;

    // volumes
    uint16_t volOut2, volHP, volMono, volPhone, volMic, volOut3, volLineIn, dacVol, recGain,
        volSidetone;

    // external stimuli
    uint16_t vAux[4];  // indexed by enum WM9705auxPin
    uint16_t penX, penY, penZ;
    bool penDown;

    // for state machine
    bool haveUnreadPenData;
    uint8_t cooIdx, numUnreadDatas;
    uint16_t otherTwo[2];

    struct AudioQueue *audioQueue;
    struct AudioQueue *micQueue;
    uint32_t micInputPhase;
    uint32_t micOutputPhase;
    int16_t micSample;

    struct ToneSegment {
        uint16_t frequency;
        uint16_t durationMs;
    } toneSegments[12];
    uint8_t toneCount, toneIndex, toneSoundId;
    uint16_t toneAmplitude;
    uint32_t tonePhase, toneSamplesRemaining;

    uint16_t simpleFrequency, simpleAmplitude;
    uint32_t simplePhase;
    uint64_t simpleSamplesRemaining;

    uint16_t *waveSamples;
    uint32_t waveCapacity, waveSampleCount, waveSampleRate, waveFramePosition, wavePhase;
    uint16_t waveChannels, waveVolume, waveSoundId;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version) {
        chunkHelper.DoBuffer16(digiRegs, sizeof(digiRegs) >> 1)
            .Do(typename T::Pack16() << addFunc1 << vendorTest)
            .Do(typename T::Pack16() << addFunc2 << pdown1)
            .Do(typename T::Pack16() << pdown2 << extdCtl)
            .Do(typename T::Pack16() << recSel << gpioCfg)
            .Do(typename T::Pack16() << gpioPolTyp << gpioSticky)
            .Do(typename T::Pack16() << gpioWake << gpioStatus)
            .Do(typename T::Pack16() << gpioSharing << dacRate)
            .Do(typename T::Pack16() << auxDacRate << adcRate)
            .Do(typename T::Pack16() << volOut2 << volHP)
            .Do(typename T::Pack16() << volMono << volPhone)
            .Do(typename T::Pack16() << volMic << volOut3)
            .Do(typename T::Pack16() << volLineIn << dacVol)
            .Do(typename T::Pack16() << recGain << volSidetone)
            .DoBuffer16(vAux, sizeof(vAux) >> 1)
            .DoBool(haveUnreadPenData)
            .Do(typename T::Pack8() << cooIdx << numUnreadDatas)
            .Do(typename T::Pack16() << otherTwo[0] << otherTwo[1]);
        if (version >= 1) {
            const size_t segmentCount = version >= 4 ? 12 : 8;
            for (size_t i = 0; i < segmentCount; ++i)
                chunkHelper.Do(typename T::Pack16() << toneSegments[i].frequency
                                                    << toneSegments[i].durationMs);
            chunkHelper.Do(typename T::Pack8() << toneCount << toneIndex << toneSoundId)
                .Do16(toneAmplitude)
                .Do32(tonePhase)
                .Do32(toneSamplesRemaining);
        }
        if (version >= 2) {
            chunkHelper.Do(typename T::Pack16() << simpleFrequency << simpleAmplitude)
                .Do32(simplePhase)
                .Do64(simpleSamplesRemaining);
        }
        if (version >= 3) {
            chunkHelper.Do32(waveSampleCount)
                .Do32(waveSampleRate)
                .Do32(waveFramePosition)
                .Do32(wavePhase)
                .Do(typename T::Pack16() << waveChannels << waveVolume)
                .Do16(waveSoundId);
        }
    }
};

static void wm9712LprvGpioRecalc(struct WM9712L *wm) {
    if (wm->penDownPin < 0) return;

    // GPIO3 can expose PENDOWN directly. Palm's PXA270 devices instead use the
    // codec's dedicated GPIO2/IRQ output, with virtual GPIO13 as the source.
    bool output = false;
    if (!(wm->gpioSharing & 0x0004)) {
        // Palm masks GW13 while a stroke is being sampled, but still needs the
        // opposite-polarity pen-up transition to end control tracking. Model
        // that transition on the dedicated IRQ output even during the mask.
        const bool penIrqEnabled = wm->addFunc1 & 0x0002;
        output = penIrqEnabled && (wm->gpioStatus & 0x2000);
        if (wm->addFunc1 & 0x0001) output = !output;
    } else if (!(wm->gpioSharing & 0x0008)) {
        output = wm->penDown;
    }

    pxaGpioSetState(wm->gpio, wm->penDownPin, output);
}

static void wm9712LprvUpdatePenGpio(struct WM9712L *wm, bool oldPenDown) {
    const uint16_t bit = 0x2000;
    const bool activeHigh = wm->gpioPolTyp & bit;
    const bool oldActive = oldPenDown == activeHigh;
    const bool active = wm->penDown == activeHigh;

    if (wm->gpioSticky & bit) {
        if (active && !oldActive) wm->gpioStatus |= bit;
    } else if (active) {
        wm->gpioStatus |= bit;
    } else {
        wm->gpioStatus &= ~bit;
    }
}

static bool wm9712LprvCodecRegR(void *userData, uint32_t regAddr, uint16_t *regValP) {
    struct WM9712L *wm = (struct WM9712L *)userData;
    enum WM9712REG which = (enum WM9712REG)regAddr;
    uint16_t val;

    switch (which) {
        case RESET:
            val = 0x6174;
            break;

        case OUT2VOL:
            val = wm->volOut2;
            break;

        case HPVOL:
            val = wm->volHP;
            break;

        case MONOOUTVOL:
            val = wm->volMono;
            break;

        case PHONEVOL:
            val = wm->volPhone;
            break;

        case MICVOL:
            val = wm->volMic;
            break;

        case LENEINVOL:
            val = wm->volLineIn;
            break;

        case SIDETONEVOL:
            val = wm->volSidetone;
            break;

        case OUT3VOL:
            val = wm->volOut3;
            break;

        case DACVOL:
            val = wm->dacVol;
            break;

        case RECSEL:
            val = wm->recSel;
            break;

        case RECGAIN:
            val = wm->recGain;
            break;

        case PDOWN1:
            val = wm->pdown1;
            break;

        case PDOWN2:
            val = wm->pdown2 & 0x7f00;
            if (!(wm->pdown2 & 0x0400)) val |= 0x0008;  // VREF ready
            if (!(wm->pdown2 & 0x0800)) val |= 0x0004;  // analogue mixers ready
            if (!(wm->pdown2 & 0x0200)) val |= 0x0002;  // DACs ready
            if (!(wm->pdown2 & 0x0100)) val |= 0x0001;  // ADCs ready
            break;

        case EXTDAUDIOID:
            val = 0x0405;
            break;

        case EXTDAUDIOCTL:
            val = wm->extdCtl;
            break;

        case DACRATE:
            val = wm->dacRate;
            break;

        case AUXDACRATE:
            val = wm->auxDacRate;
            break;

        case ADCRATE:
            val = wm->adcRate;
            break;

        case GPIOCFG:
            val = wm->gpioCfg;
            break;

        case GPIOPOLTYP:
            val = wm->gpioPolTyp;
            break;

        case GPIOSTICKY:
            val = wm->gpioSticky;
            break;

        case GPIOWAKE:
            val = wm->gpioWake;
            break;

        case GPIOSTA:
            val = wm->gpioStatus;
            break;

        case GPIOSHARE:
            val = wm->gpioSharing;
            break;

        case ADDFUNC1:
            val = wm->addFunc1;
            break;

        case VENDORTEST:
            val = wm->vendorTest;
            break;

        case ADDFUNC2:
            val = wm->addFunc2;
            break;

        case ALCCTL:
            val = wm->alcCtl;
            break;

        case ALCNOISEGATE:
            val = wm->alcNoiseGate;
            break;

        case DIGI1:
            val = wm->digiRegs[0];
            break;

        case DIGI2:
            val = wm->digiRegs[1];
            break;

        case DIGI_RES:
            val = (wm->digiRegs[2] & 0x7fff) | (wm->penDown ? 0x8000 : 0);
            wm->haveUnreadPenData = false;
            // fprintf(stderr, "touch reply (reg) 0x%04x (%s %u %u)\n", val, (val & 0x8000) ? "DN" :
            // "UP", (val >> 12) & 7, val & 0xfff);
            break;

        case VID1:
            val = 0x574D;
            break;
        case VID2:
            val = 0x4C12;
            break;

        default:
            fprintf(stderr, "unknown reg read [0x%04x]\n", (unsigned)regAddr);
            return false;
    }

    // fprintf(stderr, "codec read [0x%04x] -> %04x\n", (unsigned)regAddr, (unsigned)val);
    *regValP = val;
    return true;
}

static bool wm9712LprvCodecRegW(void *userData, uint32_t regAddr, uint16_t val) {
    struct WM9712L *wm = (struct WM9712L *)userData;
    enum WM9712REG which = (enum WM9712REG)regAddr;

    // fprintf(stderr, "codec wri [0x%04x] -> [0x%04x]\n", (unsigned)val, (unsigned)regAddr);

    switch (which) {
        case OUT2VOL:
            wm->volOut2 = val;
            break;

        case HPVOL:
            wm->volHP = val;
            break;

        case MONOOUTVOL:
            wm->volMono = val;
            break;

        case PHONEVOL:
            wm->volPhone = val;
            break;

        case MICVOL:
            wm->volMic = val;
            break;

        case LENEINVOL:
            wm->volLineIn = val;
            break;

        case SIDETONEVOL:
            wm->volSidetone = val;
            break;

        case OUT3VOL:
            wm->volOut3 = val;
            break;

        case DACVOL:
            wm->dacVol = val;
            break;

        case RECSEL:
            wm->recSel = val;
            break;

        case RECGAIN:
            wm->recGain = val;
            break;

        case PDOWN1:
            wm->pdown1 = val;
            break;

        case PDOWN2:
            wm->pdown2 = val & 0x7f00;
            break;

        case EXTDAUDIOCTL:
            wm->extdCtl = val;
            break;

        case DACRATE:
            wm->dacRate = val;
            break;

        case AUXDACRATE:
            wm->auxDacRate = val;
            break;

        case ADCRATE:
            wm->adcRate = val;
            break;

        case GPIOCFG:
            wm->gpioCfg = val;
            wm9712LprvGpioRecalc(wm);
            break;

        case GPIOPOLTYP:
        {
            const bool oldActive = wm->penDown == !!(wm->gpioPolTyp & 0x2000);
            wm->gpioPolTyp = val;
            wm9712LprvUpdatePenGpio(wm, oldActive == !!(wm->gpioPolTyp & 0x2000));
            wm9712LprvGpioRecalc(wm);
            break;
        }

        case GPIOSTICKY:
            wm->gpioSticky = val;
            wm9712LprvUpdatePenGpio(wm, wm->penDown);
            break;

        case GPIOWAKE:
            wm->gpioWake = val;
            wm9712LprvGpioRecalc(wm);
            break;

        case GPIOSTA:
            // Sticky input bits are cleared by writing zero, not overwritten.
            wm->gpioStatus &= val;
            wm9712LprvUpdatePenGpio(wm, wm->penDown);
            wm9712LprvGpioRecalc(wm);
            break;

        case GPIOSHARE:
            wm->gpioSharing = val;
            wm9712LprvGpioRecalc(wm);
            break;

        case ADDFUNC1:
            wm->addFunc1 = val;
            wm9712LprvGpioRecalc(wm);
            break;

        case VENDORTEST:
            wm->vendorTest = val;
            break;

        case ADDFUNC2:
            wm->addFunc2 = val;
            break;

        case ALCCTL:
            wm->alcCtl = val;
            break;

        case ALCNOISEGATE:
            wm->alcNoiseGate = val;
            break;

        case DIGI1:
            wm->digiRegs[0] = val;
            break;

        case DIGI2:
            wm->digiRegs[1] = val;
            break;

        default:
            fprintf(stderr, "unknown reg wri [0x%04x] -> [0x%04x]\n", (unsigned)val,
                    (unsigned)regAddr);
            return false;
    }
    return true;
}

static bool wm9712LprvUnusedRegR(void *userData, uint32_t regAddr, uint16_t *regValP) {
    return false;
}

static bool wm9712LprvUnusedRegW(void *userData, uint32_t regAddr, uint16_t val) { return false; }

static bool wm9712LprvHaveModemOutSample(struct WM9712L *wm, uint32_t *sampP);

static bool wm9712LprvModemFifoR(void *userData, uint32_t *sampP) {
    return wm9712LprvHaveModemOutSample((struct WM9712L *)userData, sampP);
}

struct WM9712L *wm9712LInit(struct PxaAC97 *ac97, struct PxaGpio *gpio, int8_t penDownPin) {
    struct WM9712L *wm = (struct WM9712L *)malloc(sizeof(*wm));

    if (!wm) ERR("cannot alloc WM9712L");

    memset(wm, 0, sizeof(*wm));

    wm->penDownPin = penDownPin;
    wm->ac97 = ac97;
    wm->gpio = gpio;

    // misc regs
    wm->addFunc1 = 0x0008;
    wm->extdCtl = 0x0410;
    wm->alcCtl = 0xb032;
    wm->alcNoiseGate = 0x3e00;

    // gpio regs
    wm->gpioCfg = 0xf83e;
    wm->gpioPolTyp = 0xffff;
    wm->gpioSharing = 0xf83e;
    wm->recSel = 0x3000;

    // volume regs
    wm->volOut2 = 0x8000;
    wm->volHP = 0x8000;
    wm->volMono = 0x8000;
    wm->volPhone = 0xc008;
    wm->volMic = 0x6808;
    wm->volLineIn = 0xe808;
    wm->volSidetone = 0xad00;
    wm->volOut3 = 0x8000;
    wm->dacVol = 0xe808;
    wm->recGain = 0x8000;

    // rates
    wm->dacRate = 0xbb80;
    wm->auxDacRate = 0xbb80;
    wm->adcRate = 0xbb80;

    pxaAC97clientAdd(ac97, Ac97PrimaryAudio, wm9712LprvCodecRegR, wm9712LprvCodecRegW, wm);
    pxaAC97clientAdd(ac97, Ac97SecondaryAudio, wm9712LprvUnusedRegR, wm9712LprvUnusedRegW, wm);
    pxaAC97clientAdd(ac97, Ac97PrimaryModem, wm9712LprvUnusedRegR, wm9712LprvUnusedRegW, wm);
    pxaAC97clientSetFifoCallbacks(ac97, Ac97PrimaryModem, wm9712LprvModemFifoR, NULL);

    return wm;
}

static void wm9712LprvStartToneSegment(struct WM9712L *wm) {
    if (wm->toneIndex >= wm->toneCount) return;
    wm->tonePhase = 0;
    wm->toneSamplesRemaining = 44100 * wm->toneSegments[wm->toneIndex].durationMs / 1000;
}

static void wm9712LprvNewAudioPlaybackSample(struct WM9712L *wm, uint32_t samp) {
    int32_t tone = 0;
    int32_t waveLeft = 0, waveRight = 0;
    if (wm->toneIndex < wm->toneCount) {
        const uint16_t frequency = wm->toneSegments[wm->toneIndex].frequency;
        if (frequency) {
            wm->tonePhase = (wm->tonePhase + frequency) % 44100;
            tone = wm->tonePhase < 22050 ? wm->toneAmplitude : -wm->toneAmplitude;
        }
        if (--wm->toneSamplesRemaining == 0) {
            ++wm->toneIndex;
            wm9712LprvStartToneSegment(wm);
        }
    }
    if (wm->simpleSamplesRemaining) {
        wm->simplePhase = (wm->simplePhase + wm->simpleFrequency) % 44100;
        tone += wm->simplePhase < 22050 ? wm->simpleAmplitude : -wm->simpleAmplitude;
        if (wm->simpleSamplesRemaining != UINT64_MAX) --wm->simpleSamplesRemaining;
    }
    if (wm->waveSampleCount) {
        const uint32_t frames = wm->waveSampleCount / wm->waveChannels;
        const uint32_t index = wm->waveFramePosition * wm->waveChannels;
        const uint32_t next = std::min(wm->waveFramePosition + 1, frames - 1) * wm->waveChannels;
        const auto sample = [wm, index, next](uint16_t channel) {
            const int32_t a = static_cast<int16_t>(wm->waveSamples[index + channel]);
            const int32_t b = static_cast<int16_t>(wm->waveSamples[next + channel]);
            const int64_t interpolated =
                (static_cast<int64_t>(a) * (44100 - wm->wavePhase) +
                 static_cast<int64_t>(b) * wm->wavePhase) /
                44100;
            return static_cast<int32_t>(interpolated * wm->waveVolume / 64);
        };
        waveLeft = sample(0);
        waveRight = sample(wm->waveChannels - 1);
        wm->wavePhase += wm->waveSampleRate;
        wm->waveFramePosition += wm->wavePhase / 44100;
        wm->wavePhase %= 44100;
        if (wm->waveFramePosition >= frames) {
            wm->waveSampleCount = 0;
            wm->waveSoundId = 0;
        }
    }
    if (tone || waveLeft || waveRight) {
        const int16_t left = static_cast<int16_t>(
            std::clamp(static_cast<int32_t>(static_cast<int16_t>(samp)) + tone + waveLeft,
                       -32768, 32767));
        const int16_t right = static_cast<int16_t>(std::clamp(
            static_cast<int32_t>(static_cast<int16_t>(samp >> 16)) + tone + waveRight, -32768,
            32767));
        samp = static_cast<uint16_t>(left) |
               (static_cast<uint32_t>(static_cast<uint16_t>(right)) << 16);
    }
    if (wm->audioQueue) audioQueuePush(wm->audioQueue, samp);
}

static bool wm9712LprvHaveAudioOutSample(struct WM9712L *wm, uint32_t *sampP) {
    wm->micInputPhase += HOST_MIC_SAMPLE_RATE;
    if (wm->micInputPhase >= PCM_PERIODIC_RATE) {
        wm->micInputPhase -= PCM_PERIODIC_RATE;

        uint32_t sourceSample;
        if (wm->micQueue && audioQueuePopChunk(wm->micQueue, &sourceSample, 1))
            wm->micSample = static_cast<int16_t>(sourceSample);
        else if (wm->micQueue)
            wm->micSample = 0;
    }

    const uint32_t requestedRate = wm->extdCtl & 1
                                       ? (wm->adcRate ? wm->adcRate : HOST_MIC_SAMPLE_RATE)
                                       : HOST_MIC_SAMPLE_RATE;
    const uint32_t sampleRate =
        requestedRate < HOST_MIC_SAMPLE_RATE ? requestedRate : HOST_MIC_SAMPLE_RATE;
    wm->micOutputPhase += sampleRate;
    if (wm->micOutputPhase < PCM_PERIODIC_RATE) return false;

    wm->micOutputPhase -= PCM_PERIODIC_RATE;
    const uint16_t sample = static_cast<uint16_t>(wm->micSample);
    *sampP = sample | (static_cast<uint32_t>(sample) << 16);
    return true;
}

static bool wm9712LprvHaveMicOutSample(struct WM9712L *wm, uint32_t *sampP) {
    *sampP = 0;
    return true;
}

static uint16_t wm9712LprvGetSample(struct WM9712L *wm, enum WM9712LsampleIdx which) {
    uint16_t ret;

    switch (which) {
        case WM9712LsampleIdxNone:
            ret = 0;
            break;

        case WM9712LsampleIdxX:
            ret = wm->penX;
            break;

        case WM9712LsampleIdxY:
            ret = wm->penY;
            break;

        case WM9712LsampleIdxPressure:
            ret = wm->penZ;
            break;

        case WM9712LsampleIdxAux1:
            ret = wm->vAux[WM9712LauxPinAux1];
            break;

        case WM9712LsampleIdxAux2:
            ret = wm->vAux[WM9712LauxPinAux2];
            break;

        case WM9712LsampleIdxBmon:
            ret = wm->vAux[WM9712LauxPinBmon];
            break;

        case WM9712LsampleIdxAux3:
            ret = wm->vAux[WM9712LauxPinAux4];
            break;

        default:
            ret = 0;
            break;
    }

    ret &= 0x0fff;

    ret |= ((uint16_t)which) << 12;

    return ret;
}

static bool wm9712LprvHaveModemOutSample(struct WM9712L *wm, uint32_t *sampP) {
    uint16_t retVal;

    // if we are not in slot mode, and we have unread data, we cannot proceed and bail out early
    if (!(wm->digiRegs[0] & 0x08) && wm->haveUnreadPenData && (wm->digiRegs[1] & 0x0200))
        return false;

    // if we are in slot mode but any slot except 5 is selected, provide no data - pxa255 cnanot get
    // it anyways, plus this is callback for modem data (slot5)
    if ((wm->digiRegs[0] & 0x08) && (wm->digiRegs[0] & 0x07)) return false;

    if ((wm->digiRegs[1] & 0xc000) != 0xc000) return false;
    // PDEN delays polling conversions until contact and stops continuous
    // conversions on pen-up, including the remaining coordinate samples.
    if ((wm->digiRegs[1] & 0x0800) && !wm->penDown) return false;

    // if we have unread data, send it and do nothing else
    if (wm->numUnreadDatas) retVal = wm->otherTwo[2 - wm->numUnreadDatas--];
    // else, if needed do a sampling (poll is set or continuous is set and pdet is off or pen is
    // down
    else if ((wm->digiRegs[0] & 0x8000) ||
             ((wm->digiRegs[0] & 0x0400) && (wm->penDown || !(wm->digiRegs[1] & 0x0800)))) {
        enum WM9712LsampleIdx addrIdx = (enum WM9712LsampleIdx)((wm->digiRegs[0] >> 12) & 7);

        // A single conversion finishes immediately. A coordinate poll stays
        // active until its last result has been produced.
        if (!(wm->digiRegs[0] & 0x0800)) wm->digiRegs[0] &= ~0x8000;

        // see if we need a set
        if (wm->digiRegs[0] & 0x0800) {
            uint16_t y;

            // get x
            retVal = wm9712LprvGetSample(wm, WM9712LsampleIdxX);

            // get y
            y = wm9712LprvGetSample(wm, WM9712LsampleIdxY);

            // get third if needed
            if (addrIdx != WM9712LsampleIdxNone) {
                wm->otherTwo[0] = y;
                wm->otherTwo[1] = wm9712LprvGetSample(wm, addrIdx);
                wm->numUnreadDatas = 2;
            } else {
                wm->otherTwo[1] = y;
                wm->numUnreadDatas = 1;
            }
        }
        // else read one thing (even if "none")
        else {
            retVal = wm9712LprvGetSample(wm, addrIdx);
        }
    }
    // else no data
    else
        return false;

    if (!wm->numUnreadDatas) wm->digiRegs[0] &= ~0x8000;

    // The conversion result is always stored in DIGI_RES. Slot mode additionally
    // exposes the same word on the selected AC-Link slot.
    wm->digiRegs[2] = retVal;
    wm->haveUnreadPenData = true;

    // provide ret val (not necessarily in the slot)
    if (wm->digiRegs[0] & 0x08) {
        *sampP = retVal | (wm->penDown ? 0x8000 : 0);
        return true;
    }

    return false;
}

void wm9712Lperiodic(struct WM9712L *wm) {
    uint32_t val;

    if (pxaAC97clientClientWantData(wm->ac97, Ac97PrimaryAudio, &val))
        wm9712LprvNewAudioPlaybackSample(wm, val);

    if (wm9712LprvHaveAudioOutSample(wm, &val))
        pxaAC97clientClientHaveData(wm->ac97, Ac97PrimaryAudio, val);

    if (wm9712LprvHaveMicOutSample(wm, &val))
        pxaAC97clientClientHaveData(wm->ac97, Ac97SecondaryAudio, val);

    if (wm9712LprvHaveModemOutSample(wm, &val))
        pxaAC97clientClientHaveData(wm->ac97, Ac97PrimaryModem, val);
}

void wm9712LsetAuxVoltage(struct WM9712L *wm, enum WM9712LauxPin which, uint32_t mV) {
    // vref is 3.3V

    if (mV > 3300)
        mV = 0xfff;
    else
        mV = (mV * 4095 + 3300 / 2) / 3300;

    wm->vAux[which] = mV;
}

void wm9712LsetPen(struct WM9712L *wm, int16_t x, int16_t y,
                   int16_t press)  // raw ADC values, negative for pen up
{
    const bool oldPenDown = wm->penDown;
    const bool newPenDown = x >= 0 && y >= 0 && press >= 0;
    // Rearm between strokes, but do not discard a coordinate pair or an
    // unread register result just because the stylus moved during a stroke.
    if (oldPenDown != newPenDown &&
        ((wm->digiRegs[0] & 0x08) || !(wm->digiRegs[1] & 0x0200) ||
         !wm->haveUnreadPenData)) {
        wm->numUnreadDatas = 0;
        wm->haveUnreadPenData = false;
    }
    if (newPenDown) {
        wm->penX = x;
        wm->penY = y;
        wm->penZ = press;
        wm->penDown = true;
        // PRP=01 is the WM9712 wake-on-pen mode. The codec automatically
        // powers the digitizer and changes PRP to 11 when contact is detected.
        if ((wm->digiRegs[1] & 0xc000) == 0x4000) wm->digiRegs[1] |= 0x8000;
    } else {
        wm->penX = 0x3fff;
        wm->penY = 0x3fff;
        wm->penZ = 0;
        wm->penDown = false;
        wm->digiRegs[0] |= 0x8000;
    }

    wm9712LprvUpdatePenGpio(wm, oldPenDown);
    wm9712LprvGpioRecalc(wm);
}

void wm9712LsetAudioQueue(struct WM9712L *wm, struct AudioQueue *audioQueue) {
    wm->audioQueue = audioQueue;
}

void wm9712LplaySystemSound(struct WM9712L *wm, uint16_t soundId, uint16_t volume) {
    // These are the tone parameters recovered from the Palm ROM sound path.
    const uint16_t amplitude = 6000 * std::min<uint16_t>(volume, 64) / 64;
    if (!amplitude) return;
    // A background click must not truncate a synchronous alarm.
    if (((wm->toneIndex < wm->toneCount && wm->toneSoundId == 5) ||
         (wm->waveSampleCount && wm->waveSoundId == 5)) &&
        soundId != 5)
        return;
    wm9712LstopSystemSound(wm);
    wm->toneAmplitude = amplitude;
    wm->toneSoundId = soundId;
    wm->toneCount = 1;
    wm->toneIndex = 0;
    wm->toneSegments[0] = {500, 70};
    if (soundId == 4) {
        wm->toneSegments[0] = {1000, 70};
    } else if (soundId == 7) {
        wm->toneSegments[0] = {200, 9};
    } else if (soundId == 5) {
        // The ROM waits 10 ms after each note and another 150 ms between
        // pulses. Preserve the final 10 ms of silence before returning.
        const WM9712L::ToneSegment alarm[] = {
            {2400, 100}, {0, 10}, {2000, 400}, {0, 160},
            {2400, 100}, {0, 10}, {2000, 400}, {0, 160},
            {2400, 100}, {0, 10}, {2000, 400}, {0, 10}};
        memcpy(wm->toneSegments, alarm, sizeof(alarm));
        wm->toneCount = 12;
    }
    wm9712LprvStartToneSegment(wm);
}

bool wm9712LplaySystemWave(struct WM9712L *wm, uint16_t soundId, uint16_t volume,
                           const int16_t *samples, uint32_t sampleCount, uint32_t sampleRate,
                           uint16_t channels) {
    if (!samples || !sampleCount || sampleCount > PALM_WAVE_MAX_BYTES ||
        (channels != 1 && channels != 2) || sampleCount % channels || sampleRate < 1000 ||
        sampleRate > 192000 || !volume)
        return false;
    if (((wm->toneIndex < wm->toneCount && wm->toneSoundId == 5) ||
         (wm->waveSampleCount && wm->waveSoundId == 5)) &&
        soundId != 5)
        return true;
    if (sampleCount > wm->waveCapacity) {
        auto *buffer =
            static_cast<uint16_t *>(realloc(wm->waveSamples, sampleCount * sizeof(uint16_t)));
        if (!buffer) return false;
        wm->waveSamples = buffer;
        wm->waveCapacity = sampleCount;
    }
    wm9712LstopSystemSound(wm);
    memcpy(wm->waveSamples, samples, sampleCount * sizeof(uint16_t));
    wm->waveSampleCount = sampleCount;
    wm->waveSampleRate = sampleRate;
    wm->waveChannels = channels;
    wm->waveVolume = std::min<uint16_t>(volume, 64);
    wm->waveSoundId = soundId;
    wm->waveFramePosition = 0;
    wm->wavePhase = 0;
    return true;
}

void wm9712LstopSystemSound(struct WM9712L *wm) {
    wm->toneCount = 0;
    wm->toneIndex = 0;
    wm->toneSoundId = 0;
    wm->toneSamplesRemaining = 0;
    wm->waveSampleCount = 0;
    wm->waveSoundId = 0;
}

void wm9712LplaySimpleSound(struct WM9712L *wm, uint32_t frequency, uint16_t amplitude,
                            int32_t durationMs) {
    wm9712LstopSimpleSound(wm);
    const uint16_t phaseStep = frequency % 44100;
    const uint16_t scaledAmplitude = 6000 * std::min<uint16_t>(amplitude, 64) / 64;
    if (!phaseStep || !scaledAmplitude || !durationMs) return;

    wm->simpleFrequency = phaseStep;
    wm->simpleAmplitude = scaledAmplitude;
    wm->simplePhase = 0;
    wm->simpleSamplesRemaining = durationMs < 0
                                     ? UINT64_MAX
                                     : static_cast<uint64_t>(durationMs) * 44100 / 1000;
}

void wm9712LstopSimpleSound(struct WM9712L *wm) {
    wm->simpleFrequency = 0;
    wm->simpleAmplitude = 0;
    wm->simplePhase = 0;
    wm->simpleSamplesRemaining = 0;
}

void wm9712LsetMicQueue(struct WM9712L *wm, struct AudioQueue *micQueue) {
    wm->micQueue = micQueue;
}

template <typename T>
void wm9712Lsave(struct WM9712L *wm, T &savestate) {
    auto chunk = savestate.GetChunk(ChunkType::wm9712L, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    wm->DoSaveLoad(helper, SAVESTATE_VERSION);
    if (wm->waveSampleCount) helper.DoBuffer16(wm->waveSamples, wm->waveSampleCount);
}

template <typename T>
void wm9712Load(struct WM9712L *wm, T &loader) {
    uint32_t version;
    auto chunk = loader.GetChunkOrFail(ChunkType::wm9712L, SAVESTATE_VERSION, "wm9712L", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    wm->DoSaveLoad(helper, version);

    if (version >= 3 && wm->waveSampleCount) {
        if (wm->waveSampleCount > PALM_WAVE_MAX_BYTES ||
            (wm->waveChannels != 1 && wm->waveChannels != 2) ||
            wm->waveSampleCount % wm->waveChannels || wm->waveSampleRate < 1000 ||
            wm->waveSampleRate > 192000 ||
            wm->waveFramePosition >= wm->waveSampleCount / wm->waveChannels ||
            wm->wavePhase >= 44100 || !wm->waveVolume || wm->waveVolume > 64) {
            loader.NotifyError();
            return;
        }
        if (wm->waveSampleCount > wm->waveCapacity) {
            auto *buffer = static_cast<uint16_t *>(
                realloc(wm->waveSamples, wm->waveSampleCount * sizeof(uint16_t)));
            if (!buffer) {
                loader.NotifyError();
                return;
            }
            wm->waveSamples = buffer;
            wm->waveCapacity = wm->waveSampleCount;
        }
        helper.DoBuffer16(wm->waveSamples, wm->waveSampleCount);
    } else if (version < 3) {
        wm->waveSampleCount = 0;
        wm->waveSoundId = 0;
    }
    wm->numUnreadDatas = 0;
    wm->haveUnreadPenData = false;
    if (version == 0 || wm->toneCount > (version >= 4 ? 12 : 8) ||
        wm->toneIndex > wm->toneCount ||
        wm->toneAmplitude > 6000 || wm->tonePhase >= 44100 ||
        (wm->toneIndex < wm->toneCount && !wm->toneSamplesRemaining))
        wm9712LstopSystemSound(wm);
    if (version < 2 || wm->simpleFrequency >= 44100 || wm->simpleAmplitude > 6000 ||
        wm->simplePhase >= 44100 ||
        (wm->simpleSamplesRemaining && (!wm->simpleFrequency || !wm->simpleAmplitude)))
        wm9712LstopSimpleSound(wm);
    wm9712LsetPen(wm, 0, 0, -1);
}

template void wm9712Lsave<Savestate<ChunkType>>(WM9712L *wm, Savestate<ChunkType> &savestate);
template void wm9712Lsave<SavestateProbe<ChunkType>>(WM9712L *wm,
                                                     SavestateProbe<ChunkType> &savestate);
template void wm9712Load<SavestateLoader<ChunkType>>(WM9712L *wm,
                                                     SavestateLoader<ChunkType> &loader);
