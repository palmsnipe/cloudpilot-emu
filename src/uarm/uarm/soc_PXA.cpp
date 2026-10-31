// clang-format off
#include "soc_generic_impl.h" // IWYU pragma: keep
// clang-format on

#include "soc_PXA.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>

#include "CPU.h"
#include "RAM.h"
#include "ROM.h"
#include "cputil.h"
#include "device.h"
#include "device_configuration.h"
#include "keys.h"
#include "pace.h"
#include "pace_patch.h"
#include "patch68k.h"
#include "patch_dispatch.h"
#include "patches.h"
#include "netlib.h"
#include "palm_wave.h"
#include "peephole.h"
#include "pxa255_DSP.h"
#include "pxa255_UDC.h"
#include "pxa270_CIF.h"
#include "pxa270_IMC.h"
#include "pxa270_KPC.h"
#include "pxa270_UDC.h"
#include "pxa270_WMMX.h"
#include "pxa_AC97.h"
#include "pxa_DMA.h"
#include "pxa_GPIO.h"
#include "pxa_I2C.h"
#include "pxa_I2S.h"
#include "pxa_IC.h"
#include "pxa_LCD.h"
#include "pxa_MMC.h"
#include "pxa_MemCtrl.h"
#include "pxa_PWM.h"
#include "pxa_PwrClk.h"
#include "pxa_identity.h"
#include "pxa_RTC.h"
#include "pxa_SSP.h"
#include "pxa_TIMR.h"
#include "pxa_UART.h"
#include "reschedule.h"
#include "rom_info5.h"
#include "syscall_dispatch.h"
#include "system_state.h"

#define SAVESTATE_VERSION 2

#define SRAM_BASE 0x5c000000ul
#define SRAM_SIZE 0x00040000ul

#define ROM_BASE 0x00000000UL
#define RAM_BASE 0xA0000000UL

#define PXA_I2C_BASE 0x40301680UL
#define PXA_PWR_I2C_BASE 0x40F00180UL

#define ORIENTATION_SYNC_MAX_CYCLES 100000ull

#define PCM_HZ_ENABLED 44300
#define PCM_HZ_DISABLED (44100 / 3)

constexpr uint16_t PALM_SOUND_ALARM = 5;
constexpr uint32_t PALM_PREF_SYSTEM_SOUND_VOLUME = 30;
constexpr uint32_t PALM_PREF_ALARM_SOUND_VOLUME = 32;
constexpr uint32_t PALM_ALARM_DURATION_MS = 1860;
constexpr uint32_t PALM_SOUND_RESOURCE_TYPE = 0x77617665;  // 'wave'
constexpr uint16_t PALM_SOUND_RESOURCE_BASE = 9999;

// Preserve only the units whose power domains survive a sleep-exit reset.
struct SleepRetainedDevices {
    PxaRtc *rtc;
    PxaTimr *timer;
    PxaI2c *powerI2c;
    SystemState *system;
    PatchDispatch *patches;
    bool keepTimer, keepI2c;

    template <typename T> void Save(T &state) {
        pxaRtcSave(rtc, state);
        if (keepTimer) pxaTimrSave(timer, state);
        if (keepI2c) pxaI2cSave(powerI2c, state, 1);
        // The guest resumes its existing Palm OS process after the boot ROM;
        // preserve the emulator-side context attached to that process too.
        systemStateSave(system, state);
        patchDispatchSave(patches, state);
        paceSave(state);
    }
    void Load(SavestateLoader<ChunkType> &state) {
        pxaRtcLoad(rtc, state);
        if (keepTimer) pxaTimrLoad(timer, state);
        if (keepI2c) pxaI2cLoad(powerI2c, state, 1);
        systemStateLoad(system, state);
        patchDispatchLoad(patches, state);
        paceLoad(state);
    }
};

struct GpioRetainedDevices {
    PxaRtc *rtc;
    PxaMemCtrlr *memory;
    template <typename T> void Save(T &state) {
        pxaRtcSave(rtc, state);
        pxaMemCtrlrSave(memory, state);
    }
    void Load(SavestateLoader<ChunkType> &state) {
        pxaRtcLoad(rtc, state);
        pxaMemCtrlrLoad(memory, state);
    }
};

struct StandbyResetDevices {
    PxaTimr *timer;
    PxaI2c *powerI2c;
    void Load(SavestateLoader<ChunkType> &state) {
        pxaTimrLoad(timer, state);
        pxaI2cLoad(powerI2c, state, 1);
    }
};

SocPXA::SocPXA(enum DeviceType5 deviceType, uint32_t ramSize, void *romData, const uint32_t romSize,
               uint8_t *nandContent, size_t nandSize, int gdbPort, uint_fast8_t socRev) {
    RomInfo5 romInfo(romData, romSize);

    struct Reschedule rescheduleCb = {.rescheduleCb = RescheduleCB, .ctx = this};
    struct GetEmuTime getEmuTime = {.getTimeF = GetTimeCB, .userdata = this};

    this->socRev = socRev;

    if (ramSize == 0) ramSize = 16 << 20;
    if (!deviceConfigurationSupportsRamSize(deviceType, ramSize))
        ERR("unsupported RAM size %u\n", ramSize);

    this->ramSize = ramSize;
    this->ramBase = RAM_BASE;

    AllocateBuffers();
    SetupScheduler();

    cpu = cpuInit(ROM_BASE, mem, ARM_MEMORY_SYSTEM_MMU, true /* xscale */, false /* omap */,
                  gdbPort, pxaCpuIdForSocRev(socRev), pxaCacheIdForSocRev(socRev), patchDispatch, pacePatch,
                  systemState);

    patchDispatchSetCpu(patchDispatch, cpu);

    syscallDispatch = initSyscallDispatch(this);
    patchContext = registerPatches(patchDispatch, syscallDispatch, cpu, systemState, deviceType,
                                   this, socRev == 2 ? PATCH_FEATURE_ALL & ~PATCH_FEATURE_NO_SLEEP
                                                     : PATCH_FEATURE_ALL);

    ram = ramInit(mem, this, RAM_BASE, ramSize, &bufferMemory, true);
    rom = romInit(mem, ROM_BASE, romData, romSize);

    void *peepholeBuffer = romGetPeepholeBuffer(rom);

    pacePatchInit(pacePatch, ROM_BASE, peepholeBuffer, romSize);
    peepholeOptimize((uint32_t *)peepholeBuffer, romSize);
    patch68kInit(deviceType == deviceTypeZire72 || deviceType == deviceTypeTX
                     ? 0
                     : (romInfo.NeedsNandPatch() ? PATCH_68K_NVFS : 0));

    vSD = vsdInit(sdCardRead, sdCardWrite, 0);

    switch (deviceGetRamTerminationStyle()) {
        case RamTerminationMirror:

            // ram mirror for ram probe code
            ramMirror = ramInit(mem, this, RAM_BASE + ramSize, ramSize, &bufferMemory, false);
            break;

        case RamTerminationWriteIgnore:
            ERR("termination not supported");
            break;

        case RamTerminationNone:
            break;

        default:
            __builtin_unreachable();
            break;
    }

    ic = pxaIcInit(cpu, mem, this, socRev);
    dma = pxaDmaInit(mem, rescheduleCb, ic);

    if (socRev == 0 || socRev == 1) {
        dsp = pxa255dspInit(cpu);
    } else if (socRev == 2) {
        wmmx = pxa270wmmxInit(cpu);
        imc = pxaImcInit(mem);
        kpc = pxaKpcInit(mem, ic);
        sram = ramInit(mem, this, SRAM_BASE, SRAM_SIZE, &bufferSram, false);
    }

    gpio = pxaGpioInit(mem, ic, socRev);
    // Both Palm boards connect their keys to the same PXA27x matrix pins.
    if (socRev == 2 && (deviceType == deviceTypeTX || deviceType == deviceTypeZire72))
        pxaKpcSetGpio(kpc, gpio);
    tmr = pxaTimrInit(mem, ic, socRev == 2);
    if (socRev == 2) {
        pxaGpioSetTimer(gpio, tmr);
        pxaTimrSetReschedule(tmr, rescheduleCb);
    }
    rtc = pxaRtcInit(mem, ic, nullptr, nullptr, socRev == 2);
    ffUart = pxaUartInit(mem, rescheduleCb, ic, dma, PXA_FFUART_BASE, PXA_I_FFUART, DMA_CMR_FFUART_RX);
    stUart = pxaUartInit(mem, rescheduleCb, ic, dma, PXA_STUART_BASE, PXA_I_STUART, DMA_CMR_STUART_RX);
    btUart = pxaUartInit(mem, rescheduleCb, ic, dma, PXA_BTUART_BASE, PXA_I_BTUART, DMA_CMR_BTUART_RX);

    if (socRev != 2) {
        hwUart = pxaUartInit(mem, rescheduleCb, ic, dma, PXA_HWUART_BASE, PXA_I_HWUART, -1);
    }

    pwrClk = pxaPwrClkInit(cpu, mem, this, socRev == 2, ic);
    if (socRev == 2) pxaPwrClkSetGpio(pwrClk, gpio);
    pxaRtcSetWakeCallback(rtc, [](void *context) {
        pxaPwrClkRtcMatch(static_cast<PxaPwrClk *>(context));
    }, pwrClk);

    if (socRev == 2) {
        pwrI2c = pxaI2cInit(mem, ic, dma, PXA_PWR_I2C_BASE, PXA_I_PWR_I2C);
    }

    i2c = pxaI2cInit(mem, ic, dma, PXA_I2C_BASE, PXA_I_I2C);
    memCtrl = pxaMemCtrlrInit(mem, socRev);
    ac97 = pxaAC97Init(mem, ic, dma);

    // SSP/SSP1
    ssp[0] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_SSP1_BASE, PXA_I_SSP, DMA_CMR_SSP_RX);

    if (socRev == 0 || socRev == 1) {
        // NSSP
        ssp[1] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_NSSP_BASE, PXA_I_NSSP, DMA_CMR_NSSP_RX);
        udc1 = pxa255UdcInit(mem, ic, dma);
    }

    if (socRev == 1) {
        // ASSP
        ssp[2] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_ASSP_BASE, PXA_I_ASSP, DMA_CMR_ASSP_RX);
    }

    if (socRev == 2) {
        // SSP2
        ssp[1] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_SSP2_BASE, PXA_I_SSP2, DMA_CMR_SSP2_RX);

        // SSP3
        ssp[2] = pxaSspInit(mem, rescheduleCb, ic, dma, PXA_SSP3_BASE, PXA_I_SSP3, DMA_CMR_SSP3_RX);

        for (unsigned i = 0; i < 3; ++i) pxaSspSetTimer(ssp[i], tmr, i + 1);

        udc2 = pxa270UdcInit(mem, ic, dma);
    }

    i2s = pxaI2sInit(mem, ic, dma);

    if (socRev == 2)
        cif = pxaCifInit(mem, dma, ic, i2c, deviceType == deviceTypeZire72, rescheduleCb);

    pwm[0] = pxaPwmInit(mem, PXA_PWM0_BASE);
    pwm[1] = pxaPwmInit(mem, PXA_PWM1_BASE);

    if (socRev == 2) {
        pwm[2] = pxaPwmInit(mem, PXA_PWM2_BASE);
        pwm[3] = pxaPwmInit(mem, PXA_PWM3_BASE);
    }

    mmc = pxaMmcInit(mem, ic, dma, socRev == 2);

    displayConfiguration =
        deviceConfigurationDisplayConfigForMode(deviceConfigurationDefaultDisplayMode(deviceType));

    lcd = pxaLcdInit(mem, this, ic, &bufferLcd, displayConfiguration.width,
                     displayConfiguration.height);

    kp = keypadInit(gpio, true);

    struct SocPeriphs sp = {};
    sp.mem = mem;
    sp.soc = this;
    sp.gpio = gpio;
    sp.i2c = i2c;
    sp.i2s = i2s;
    sp.ac97 = ac97;
    sp.ssp = ssp[0];
    sp.ssp2 = ssp[1];
    sp.ssp3 = ssp[2];
    if (socRev == 2) sp.kpc = kpc;
    sp.uarts[0] = ffUart;
    sp.uarts[1] = hwUart;
    sp.uarts[2] = stUart;
    sp.uarts[3] = btUart;

    dev = deviceSetup(deviceType, &sp, rescheduleCb, getEmuTime, kp, vSD, nandContent, nandSize,
                      &bufferNand);

    nand = sp.nand;

    powerOnState->Save(*this);
    SdEject();
}

uint64_t SocPXA::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (deviceGetType(dev) == deviceTypeTX && !pacePatch->enterPace && !sdPacePatchBlocked) {
        pacePatchScanCycles += maxCycles;
        if (pacePatchScanCycles >= cyclesPerSecond) {
            pacePatchScanCycles %= cyclesPerSecond;
            PatchPaceFromRam();
        }
    }

    const uint64_t cycles = SocGeneric<SocPXA>::Run(maxCycles, cyclesPerSecond);

    if (sdPacePatchBlocked) {
        if (pxaMmcTakeActivity(mmc)) {
            sdMmcActivitySeen = true;
            sdMmcLastActivity = scheduler->GetTime();
        } else if (sdMmcActivitySeen &&
                   scheduler->GetTime() - sdMmcLastActivity >= 500_msec) {
            sdPacePatchBlocked = false;
            pacePatchScanCycles = 0;
            PatchPaceFromRam();
        }
    } else {
        pxaMmcTakeActivity(mmc);
    }

    return cycles;
}

uint32_t *SocPXA::GetPendingFrame(uint32_t &firstDirtyLine, uint32_t &lastDirtyLine) {
    firstDirtyLine = 0;
    lastDirtyLine = displayConfiguration.height - 1;

    return pxaLcdGetPendingFrame(lcd);
}

void SocPXA::ResetPendingFrame() { return pxaLcdResetPendingFrame(lcd); }

uint32_t *SocPXA::GetCurrentFrame() { return pxaLcdGetCurrentFrame(lcd); }

DeviceType5 SocPXA::GetDeviceType() { return deviceGetType(dev); }

DisplayMode SocPXA::GetDisplayMode() {
    return deviceConfigurationDefaultDisplayMode(deviceGetType(dev));
}

void SocPXA::SuspendTimerInterrupts(bool suspendInterrupts) {
    pxaTimrSuspendInterrupts(tmr, suspendInterrupts);
}

bool SocPXA::LcdEnabled() { return pxaLcdIsEnabled(lcd); }

bool SocPXA::SetCameraImage(const uint8_t *pixels, uint32_t width, uint32_t height,
                            uint32_t pitch) {
    return cif && pxaCifSetRgbImage(cif, pixels, width, height, pitch);
}

void SocPXA::SyncOrientation() {
    if (orientationSyncCountdown == 0) return;
    if (orientationSyncCountdown > 1) {
        --orientationSyncCountdown;
        return;
    }

    if (!systemStateIsUiInitialized(systemState) ||
        syscallDispatchInProgress(syscallDispatch) ||
        !syscallDispatchM68kSupport(syscallDispatch) ||
        !syscallDispatchTryPrepare(syscallDispatch, ORIENTATION_SYNC_MAX_CYCLES))
        return;

    const uint16_t orientation =
        syscall68k_SysGetOrientation(syscallDispatch, SC_EXECUTE_FULL);
    if (orientation >= 1 && orientation <= 4 &&
        orientation != systemStateGetOrientation(systemState)) {
        systemStateSetOrientation(systemState, orientation);
        orientationSyncRetries = 0;
    } else if (orientationSyncRetries > 1) {
        --orientationSyncRetries;
        orientationSyncCountdown = 6;
        return;
    }

    orientationSyncCountdown = 0;
}

bool SocPXA::PatchPaceFromRam() {
    if (deviceGetType(dev) != deviceTypeTX) return false;
    if (sdPacePatchBlocked) return false;
    if (!pacePatchTryInit(pacePatch, RAM_BASE, bufferMemory.buffer, ramSize)) return false;

    cpuInvalidateICacheRange(cpu, pacePatch->enterPace, 12);
    return true;
}

void SocPXA::TryPatchPaceAfterRamWrite(uint32_t address, uint32_t size) {
    static const uint32_t paceFirstInstruction = 0xe92d4ff1;
    static const uint32_t paceLastInstruction = 0xe12fff1e;
    static const uint32_t pacePatternSize = 104;
    static const uint32_t paceLastCalloutOffset = 0x25b30 - 0x1fd28;

    if (deviceGetType(dev) != deviceTypeTX || address < RAM_BASE ||
        address - RAM_BASE + size > ramSize)
        return;
    if (sdPacePatchBlocked) return;

    if (pacePatch->enterPace != 0 &&
        (address + size <= pacePatch->enterPace ||
         address >= pacePatch->enterPace + pacePatternSize))
        return;

    const uint32_t offset = address - RAM_BASE;
    const uint8_t *written = bufferMemory.buffer + offset;

    if (pacePatchCandidate != 0 &&
        address <= pacePatchCandidate + paceLastCalloutOffset &&
        address + size >= pacePatchCandidate + paceLastCalloutOffset + sizeof(uint32_t)) {
        const uint32_t candidateOffset = pacePatchCandidate - RAM_BASE;
        if (pacePatchTryInit(pacePatch, pacePatchCandidate,
                             bufferMemory.buffer + candidateOffset, pacePatternSize)) {
            cpuInvalidateICacheRange(cpu, pacePatchCandidate, 12);
            pacePatchCandidate = 0;
            return;
        }
    }

    for (uint32_t i = 0; i + sizeof(uint32_t) <= size; i += sizeof(uint32_t)) {
        uint32_t instruction;
        memcpy(&instruction, written + i, sizeof(instruction));
        if (instruction != paceLastInstruction ||
            offset + i + sizeof(instruction) < pacePatternSize)
            continue;

        const uint32_t candidateOffset = offset + i + sizeof(instruction) - pacePatternSize;
        const uint32_t candidateAddress = RAM_BASE + candidateOffset;
        if (candidateAddress == pacePatch->enterPace &&
            *(const uint32_t *)(bufferMemory.buffer + candidateOffset) ==
                paceFirstInstruction)
            pacePatch->enterPace = 0;

        if (pacePatchTryInit(pacePatch, candidateAddress,
                             bufferMemory.buffer + candidateOffset, pacePatternSize)) {
            cpuInvalidateICacheRange(cpu, candidateAddress, 12);
            pacePatchCandidate = 0;
        } else {
            pacePatchCandidate = candidateAddress;
        }
    }
}

void SocPXA::OnSetPcmInputEnabled() { UpdateSchedulePcm(); }

void SocPXA::OnSetMicQueue(struct AudioQueue *micQueue) { deviceSetMicQueue(dev, micQueue); }

void SocPXA::OnPenUp() {
    const bool portraitRotationControl = penX >= 250 && penX <= 282 && penY >= 448;
    const bool landscapeRotationControl = penX >= 37 && penX <= 69 && penY < 32;
    if (deviceGetType(dev) == deviceTypeTX &&
        (portraitRotationControl || landscapeRotationControl)) {
        orientationSyncCountdown = 3;
        orientationSyncRetries = 10;
    }
}


uint32_t SocPXA::DispatchTicks(uint32_t clientType, uint32_t batchedTicks) {
    if (socRev == 2 && pxaPwrClkCpuHeld(pwrClk) &&
        clientType != SCHEDULER_TASK_RTC && clientType != SCHEDULER_TASK_AUX_3)
        return 1;
    if (socRev == 2 && sleeping && pxaPwrClkLowPowerMode(pwrClk) >= 2) {
        const uint32_t piMode = (pxaPwrClkLowPowerConfig(pwrClk) >> 2) & 3;
        if (clientType == SCHEDULER_TASK_TIMER && piMode != 2) return 0;
        if (clientType == SCHEDULER_TASK_LCD || clientType == SCHEDULER_TASK_I2S ||
            clientType == SCHEDULER_TASK_PCM || clientType == SCHEDULER_TASK_AUX_1)
            return 0;
    }
    switch (clientType) {
        case SCHEDULER_TASK_TIMER:
            pxaTimrTick(tmr, batchedTicks);

            if (pxaTimrTakeWatchdogReset(tmr)) {
                watchdogResetRequested = true;
                scheduler->StopAfterCurrentTask();
                return 0;
            }

            return sleeping ? pxaTimrTicksToNextInterrupt(tmr) : 1;

        case SCHEDULER_TASK_RTC:
            pxaRtcTick(rtc);
            return 1;

        case SCHEDULER_TASK_LCD:
            pxaLcdTick(lcd);
            return 1;

        case SCHEDULER_TASK_I2S:
            pxaI2sPeriodic(i2s);
            return 1;

        case SCHEDULER_TASK_PCM:
            if (!syscallDispatchInProgress(syscallDispatch)) devicePcmPeriodic(dev);
            return (socRev != 2 && pcmSuspended && pcmEnabled && !pcmInputEnabled) ? 0 : 1;

        case SCHEDULER_TASK_AUX_1:
            CycleBatch0();
            return Batch0Required() ? 1 : 0;

        case SCHEDULER_TASK_AUX_2:
            PumpEventQueues();
            return 1;

        case SCHEDULER_TASK_AUX_3:
            pxaRtcTickMs(rtc, batchedTicks);
            return 1;

        default:
            ERR("invalid client type\n");
    }
}

void SocPXA::OnSetFramebufferDirty() { pxaLcdSetFramebufferDirty(lcd); }

bool SocPXA::OnSleep() {
    const uint8_t mode = socRev == 2 ? pxaPwrClkLowPowerMode(pwrClk) : 0;
    if (mode < 2 && cpuHasPendingInterrupt(cpu)) return false;

    if (mode < 2)
        scheduler->RescheduleTaskAtLeast(SCHEDULER_TASK_TIMER, pxaTimrTicksToNextInterrupt(tmr));
    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);

    return true;
}

bool SocPXA::MayWakeFromInterrupt() {
    return socRev != 2 || pxaPwrClkLowPowerMode(pwrClk) < 2;
}

void SocPXA::OnInterruptWhileSleeping(uint8_t source) {
    if (socRev == 2) pxaPwrClkPiInterrupt(pwrClk, source);
}

void SocPXA::OnEnteredSleep() {
    if (socRev == 2) {
        const uint8_t mode = pxaPwrClkLowPowerMode(pwrClk);
        if (mode >= 2) {
            if (mode == 7 && pxaPwrClkCaptureInputs(pwrClk).faultDeepSleep) {
                // Manual §3.6.10.2 step 8a: discard prior GPIO/RTC wakes.
                pxaGpioClearDetectedEdges(gpio);
                pxaRtcClearAlarmStatus(rtc);
            }
            const uint32_t config = pxaPwrClkLowPowerConfig(pwrClk);
            // Powered-off SRAM has indeterminate contents. Use zero as a
            // deterministic representation and mark the affected pages dirty.
            for (unsigned bank = 0; bank < 4; ++bank) {
                if (mode != 7 && (config & (1u << (8 + bank)))) continue;
                memset(bufferSram.buffer + bank * 0x10000, 0, 0x10000);
                memoryBufferMarkRangeDirty(&bufferSram, bank * 0x10000, 0x10000);
            }
            for (uint32_t task : {SCHEDULER_TASK_LCD, SCHEDULER_TASK_I2S,
                                  SCHEDULER_TASK_PCM, SCHEDULER_TASK_AUX_1})
                scheduler->UnscheduleTask(task);
            if (((config >> 2) & 3) != 2) scheduler->UnscheduleTask(SCHEDULER_TASK_TIMER);
        }
        pxaKpcRefreshMatrixPins(kpc);
        pxaPwrClkCheckKeyboardWake(pwrClk);
    }
}

void SocPXA::OnWakeup() {
    const uint8_t oldMode = socRev == 2 ? pxaPwrClkLowPowerMode(pwrClk) : 0;
    const uint32_t oldConfig = socRev == 2 ? pxaPwrClkLowPowerConfig(pwrClk) : 0;
    const uint8_t mode = socRev == 2 ? pxaPwrClkWake(pwrClk) : 0;
    if (oldMode == 2 && !(oldConfig & 0x0c)) {
        StandbyResetDevices resetDevices{tmr, pwrI2c};
        SavestateLoader<ChunkType> loader;
        if (!loader.Load(powerOnState->GetBuffer(), powerOnState->GetSize(), resetDevices))
            ERR("cannot reset powered-off standby peripherals");
        pxaPwrClkResetStandbyPi(pwrClk);
    }
    if (mode >= 2) {
        // An active PI clock may have accumulated ticks in a batch awaiting a
        // future interrupt. Deliver them before a sleep-exit reset captures the
        // retained timer, preserving its clock phase. A timer-triggered wake is
        // already delivering its batch and will resume single ticks on return.
        if (!scheduler->IsDispatchingTask(SCHEDULER_TASK_TIMER)) {
            if (((oldConfig >> 2) & 3) == 2)
                DispatchTicks(SCHEDULER_TASK_TIMER,
                              scheduler->TakePendingTicks(SCHEDULER_TASK_TIMER, 1));
            else
                scheduler->ScheduleTaskFrequency(SCHEDULER_TASK_TIMER, 3250000, 1);
        }
        scheduler->ScheduleTask(SCHEDULER_TASK_LCD, 1_sec / (64 * 3 * 60), 1);
        if (deviceI2sConnected()) scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 1_sec / 44100, 1);
        UpdateSchedulePcm();
        scheduler->ScheduleTask(SCHEDULER_TASK_AUX_1, 36_sec / 3686400ULL, 1);
        if (mode == 3 || mode == 7) scheduler->StopAfterCurrentTask();
    } else {
        scheduler->RescheduleTaskAtLeast(SCHEDULER_TASK_TIMER, 1);
    }
    cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
}

void SocPXA::OnSetAudioQueue(struct AudioQueue *audioQueue) {
    deviceSetAudioQueue(dev, socRev == 2 && !pcmEnabled ? nullptr : audioQueue);
}

uint32_t SocPXA::PlaySystemSound(uint16_t soundId) {
    // Palm OS uses separate 0..64 preferences for alarms and system beeps.
    const uint32_t volume = syscall_PrefGetPreference(
        syscallDispatch, soundId == PALM_SOUND_ALARM ? PALM_PREF_ALARM_SOUND_VOLUME
                                                     : PALM_PREF_SYSTEM_SOUND_VOLUME);
    if (!volume) return 0;

    PalmWave wave;
    std::vector<uint8_t> resource;
    bool haveWave = soundId >= 1 && soundId <= 7 &&
                    (soundId == PALM_SOUND_ALARM || (audioQueue && pcmEnabled)) &&
                    syscall_DmReadResource(syscallDispatch, PALM_SOUND_RESOURCE_TYPE,
                                           PALM_SOUND_RESOURCE_BASE + soundId,
                                           PALM_WAVE_MAX_BYTES, resource) &&
                    palmWaveDecode(resource.data(), resource.size(), wave);
    if (audioQueue && pcmEnabled) {
        if (haveWave)
            haveWave = devicePlaySystemWave(dev, soundId, std::min(volume, 64u), wave.samples.data(),
                                            wave.samples.size(), wave.sampleRate, wave.channels);
        if (!haveWave) devicePlaySystemSound(dev, soundId, std::min(volume, 64u));
    }
    if (soundId != PALM_SOUND_ALARM) return 0;

    const uint32_t ticksPerSecond = syscall_SysTicksPerSecond(syscallDispatch);
    const uint64_t ticks = haveWave
                               ? (static_cast<uint64_t>(wave.samples.size() / wave.channels) *
                                      ticksPerSecond +
                                  wave.sampleRate - 1) /
                                     wave.sampleRate
                               : (static_cast<uint64_t>(ticksPerSecond) * PALM_ALARM_DURATION_MS +
                                  999) /
                                     1000;
    return std::min<uint64_t>(ticks, UINT32_MAX);
}

void SocPXA::PlaySimpleSound(uint32_t frequency, uint16_t amplitude, int32_t durationMs) {
    if (audioQueue && pcmEnabled) devicePlaySimpleSound(dev, frequency, amplitude, durationMs);
}

void SocPXA::StopSimpleSound() { deviceStopSimpleSound(dev); }

void SocPXA::OnSetPcmOutputEnabled() {
    if (!pcmEnabled) {
        deviceStopSystemSound(dev);
        deviceStopSimpleSound(dev);
    }
    if (socRev == 2) OnSetAudioQueue(audioQueue);
    SchedulePcmTask();
}

void SocPXA::OnSetPcmSuspended() {
    if (socRev == 2) {
        // Backpressure is a host presentation hint, not an AC-link clock
        // control. Keep guest DMA running and retain the bounded host queue.
        UpdateSchedulePcm();
        return;
    }
    if (!pcmEnabled && !pcmInputEnabled) return;

    scheduler->RescheduleTask(SCHEDULER_TASK_PCM, (pcmSuspended && !pcmInputEnabled) ? 0 : 1);
    if (!pcmSuspended) cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
}

void SocPXA::OnSdInsert() {
    if (deviceGetType(dev) == deviceTypeTX) {
        sdPacePatchBlocked = true;
        sdMmcActivitySeen = false;
        pxaMmcTakeActivity(mmc);

        if (pacePatch->enterPace) {
            const uint32_t paceEntry = pacePatch->enterPace;
            if (!pacePatchRemove(pacePatch, RAM_BASE, bufferMemory.buffer, ramSize))
                ERR("failed to suspend Palm TX PACE patch for SD card mount\n");

            cpuInvalidateICacheRange(cpu, paceEntry, 12);
            pacePatchCandidate = 0;
            Reset();
        }
    }

    vsdReset(vSD, sdCardSectorCount());
    pxaMmcInsert(mmc, vSD);
    deviceSetSdCardInserted(dev, true);
}

void SocPXA::OnSdRemount() { pxaMmcInsert(mmc, vSD); }

void SocPXA::OnSdEject() {
    vsdReset(vSD, 0);
    pxaMmcInsert(mmc, nullptr);
    deviceSetSdCardInserted(dev, false);

    if (sdPacePatchBlocked) {
        sdPacePatchBlocked = false;
        sdMmcActivitySeen = false;
        PatchPaceFromRam();
    }
}

void SocPXA::OnTouch(int x, int y) { deviceTouch(dev, x, y); }

void SocPXA::OnEngageKey(KeyId key, bool down) {
    deviceKey(dev, key, down);
    keypadKeyEvt(kp, key, down);
}

void SocPXA::OnReset() {
    netlibReset();
    pxaLcdResetPaletteBuffer(lcd);
    if (nand) nandResetPageBuffer(nand);
    // Reset the controller without releasing switches still held by the host.
    for (unsigned key = keyIdHard1; key <= keyIdPower; ++key)
        if (heldPhysicalKeys & (1u << key)) OnEngageKey(static_cast<KeyId>(key), true);
}

void SocPXA::OnWatchdogReset() {
    const uint32_t resetStatus = pxaPwrClkResetStatus(pwrClk) | 2u | (sleeping ? 4u : 0u);
    const uint32_t rtcTrim = pxaRtcTrim(rtc);
    Reset();
    if (socRev == 2) pxaRtcWatchdogReset(rtc, rtcTrim);
    pxaPwrClkSetResetStatus(pwrClk, resetStatus);
}

void SocPXA::Reset() {
    if (socRev != 2) return SocGeneric<SocPXA>::Reset();
    const auto inputs = pxaPwrClkCaptureInputs(pwrClk);
    PxaPowerInputs physical;
    physical.gpioAsserted = inputs.gpioAsserted;
    physical.faults = inputs.faults;
    physical.suppliesStable = inputs.suppliesStable;
    physical.frequencyChange = inputs.frequencyChange;
    SocGeneric<SocPXA>::Reset();
    pxaPwrClkRestoreInputs(pwrClk, physical, GetTime());
    pxaGpioSetState(gpio, 1, !physical.gpioAsserted);
}

void SocPXA::SetGpioResetInput(bool asserted) { pxaGpioSetState(gpio, 1, !asserted); }
void SocPXA::SetPowerFaultInputs(bool battery, bool vdd) {
    pxaPwrClkSetFaultInputs(pwrClk, battery, vdd);
}
void SocPXA::SetPowerSuppliesStable(bool stable) { pxaPwrClkSetSuppliesStable(pwrClk, stable); }
void SocPXA::SetFrequencyChangeActive(bool active) { pxaPwrClkSetFrequencyChange(pwrClk, active); }
uint64_t SocPXA::NextInputEvent() { return pxaPwrClkNextInputEvent(pwrClk); }
bool SocPXA::CpuHeldInReset() { return pxaPwrClkCpuHeld(pwrClk); }
bool SocPXA::CanWake() { return pxaPwrClkCanWake(pwrClk); }

void SocPXA::OnPendingReset() {
    if (socRev != 2) return;
    pxaPwrClkProcessInputs(pwrClk);
    const auto inputs = pxaPwrClkCaptureInputs(pwrClk);
    const uint64_t inputTime = GetTime();
    if (inputs.gpioResetPending) {
        const auto power = pxaPwrClkCaptureRetained(pwrClk);
        auto pins = pxaGpioCaptureSleepState(gpio);
        pins.holding = false;
        GpioRetainedDevices retained{rtc, memCtrl};
        Savestate<ChunkType> state;
        if (!state.Save(retained)) ERR("cannot save GPIO-reset retained state");
        Reset();
        pxaPwrClkRestoreInputs(pwrClk, inputs, inputTime);
        pxaGpioRestoreSleepState(gpio, pins);
        pxaPwrClkRestoreGpioReset(pwrClk, power);
        SavestateLoader<ChunkType> loader;
        if (!loader.Load(state.GetBuffer(), state.GetSize(), retained))
            ERR("cannot restore GPIO-reset retained state");
        return;
    }
    if (!pxaPwrClkSleepResetPending(pwrClk)) return;
    const auto power = pxaPwrClkCaptureRetained(pwrClk);
    const bool fault = inputs.faultDeepSleep;
    const auto gpioSleep = pxaGpioCaptureSleepState(gpio);
    SleepRetainedDevices retained{rtc, tmr, pwrI2c, systemState, patchDispatch,
                                  !fault && (power.pslr & 0x0c) != 0,
                                  !fault && (power.pcfr & 0x40) != 0};
    Savestate<ChunkType> state;
    if (!state.Save(retained)) ERR("cannot save sleep-retained peripheral state");
    Reset();
    pxaPwrClkRestoreInputs(pwrClk, inputs, inputTime);
    pxaGpioRestoreSleepState(gpio, gpioSleep);
    pxaPwrClkRestoreRetained(pwrClk, power);
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(state.GetBuffer(), state.GetSize(), retained))
        ERR("cannot restore sleep-retained peripheral state");
}

void SocPXA::OnPrepareSave(Savestate<ChunkType> &state) {
    if (socRev != 2) return;
    const size_t bytes = pxaCifSavestateFrameBytes(cif);
    if (bytes != cifSavestateFrameBytes) {
        state.Reset();
        cifSavestateFrameBytes = bytes;
    }
}

void SocPXA::OnLoad(SavestateLoader<ChunkType> &loader) {
    vsdLoad(vSD, loader);
    scheduler->EnsureTaskFrequency(SCHEDULER_TASK_TIMER, socRev == 2 ? 3250000 : 3686400);
    if (socRev == 2) scheduler->EnsureTaskPeriod(SCHEDULER_TASK_AUX_3, 1_msec, 1);
    // Load the wake policy before peripherals recalculate their interrupt lines.
    pxaPwrClkLoad(pwrClk, loader);
    pxaDmaLoad(dma, loader);

    pxaUartLoad(ffUart, loader, 0);
    if (socRev != 2) pxaUartLoad(hwUart, loader, 1);
    pxaUartLoad(stUart, loader, 2);
    pxaUartLoad(btUart, loader, 3);

    pxaSspLoad(ssp[0], loader, 0);
    pxaSspLoad(ssp[1], loader, 1);
    if (socRev > 0) pxaSspLoad(ssp[2], loader, 2);

    pxaGpioLoad(gpio, loader);
    pxaAC97Load(ac97, loader);
    pxaI2sLoad(i2s, loader);
    pxaI2cLoad(i2c, loader, 0);
    pxaIcLoad(ic, loader);
    if (socRev == 2) pxaIcPowerFault(ic, (pxaPwrClkCaptureRetained(pwrClk).pmcr & 0x20) != 0);
    pxaMemCtrlrLoad(memCtrl, loader);
    if (socRev == 2) pxaI2cLoad(pwrI2c, loader, 1);

    pxaPwmLoad(pwm[0], loader, 0);
    pxaPwmLoad(pwm[1], loader, 1);
    if (socRev == 2) {
        pxaPwmLoad(pwm[2], loader, 2);
        pxaPwmLoad(pwm[3], loader, 3);
    }

    pxaTimrLoad(tmr, loader);
    pxaMmcLoad(mmc, loader);
    pxaRtcLoad(rtc, loader);
    pxaLcdLoad(lcd, loader);

    if (socRev < 2) {
        pxa255dspLoad(dsp, loader);
        pxa255UdcLoad(udc1, loader);
    } else {
        pxaImcLoad(imc, loader);
        pxaKpcLoad(kpc, loader);
        if (!loader.HasChunk(ChunkType::pxa270kpc) &&
            (deviceGetType(dev) == deviceTypeTX || deviceGetType(dev) == deviceTypeZire72))
            pxaKpcRestoreLegacyPalmMatrix(kpc);
        pxa270UdcLoad(udc2, loader);
        pxaCifLoad(cif, loader);
    }

    deviceLoad(dev, loader);

    if (socRev == 2 && sleeping) pxaPwrClkCheckKeyboardWake(pwrClk);

    SchedulePcmTask();
    keypadReset(kp);
    SetFramebufferDirty();
    UpdateSchedulePcm();
}

template <typename T>
void SocPXA::OnSave(T &savestate) {
    vsdSave(vSD, savestate);

    pxaUartSave(ffUart, savestate, 0);
    if (socRev != 2) pxaUartSave(hwUart, savestate, 1);
    pxaUartSave(stUart, savestate, 2);
    pxaUartSave(btUart, savestate, 3);

    pxaSspSave(ssp[0], savestate, 0);
    pxaSspSave(ssp[1], savestate, 1);
    if (socRev > 0) pxaSspSave(ssp[2], savestate, 2);

    pxaGpioSave(gpio, savestate);
    pxaAC97Save(ac97, savestate);
    pxaDmaSave(dma, savestate);
    pxaI2sSave(i2s, savestate);
    pxaI2cSave(i2c, savestate);
    pxaIcSave(ic, savestate);
    pxaMemCtrlrSave(memCtrl, savestate);
    pxaPwrClkSave(pwrClk, savestate);
    if (socRev == 2) pxaI2cSave(pwrI2c, savestate, 1);

    pxaPwmSave(pwm[0], savestate, 0);
    pxaPwmSave(pwm[1], savestate, 1);
    if (socRev == 2) {
        pxaPwmSave(pwm[2], savestate, 2);
        pxaPwmSave(pwm[3], savestate, 3);
    }

    pxaTimrSave(tmr, savestate);
    pxaMmcSave(mmc, savestate);
    pxaRtcSave(rtc, savestate);
    pxaLcdSave(lcd, savestate);

    if (socRev < 2) {
        pxa255dspSave(dsp, savestate);
        pxa255UdcSave(udc1, savestate);
    } else {
        pxaImcSave(imc, savestate);
        pxaKpcSave(kpc, savestate);
        pxa270UdcSave(udc2, savestate);
        pxaCifSave(cif, savestate);
    }

    deviceSave(dev, savestate);
}

void SocPXA::AllocateBuffers() {
    size_t memoryBufferSize = ramSize + 2 * MEMORY_BUFFER_GRANULARITY;
    if (socRev == 2) memoryBufferSize += SRAM_SIZE;

    bool success = memoryBufferAllocate(&bufferMemory, memoryBufferSize);

    size_t offset = ramSize;

    success = success && memoryBufferGetSubBuffer(&bufferMemory, &bufferNand, offset,
                                                  MEMORY_BUFFER_GRANULARITY);
    offset += MEMORY_BUFFER_GRANULARITY;

    success = success && memoryBufferGetSubBuffer(&bufferMemory, &bufferLcd, offset,
                                                  MEMORY_BUFFER_GRANULARITY);
    offset += MEMORY_BUFFER_GRANULARITY;

    if (socRev == 2)
        success =
            success && memoryBufferGetSubBuffer(&bufferMemory, &bufferSram, offset, SRAM_SIZE);

    if (!success) ERR("failed to allocate memory buffers");
}

void SocPXA::SetupScheduler() {
    // PXA25x uses 3.6864 MHz; the PXA27x timer uses 3.25 MHz.
    scheduler->ScheduleTaskFrequency(SCHEDULER_TASK_TIMER, socRev == 2 ? 3250000 : 3686400, 1);

    // RTC: 1 Hz
    scheduler->ScheduleTask(SCHEDULER_TASK_RTC, 1_sec, 1);
    if (socRev == 2) scheduler->ScheduleTask(SCHEDULER_TASK_AUX_3, 1_msec, 1);

    // LCD: one frame every 64 ticks, 3 ticks per frame, 60 FPS -> 11.52 kHz
    scheduler->ScheduleTask(SCHEDULER_TASK_LCD, 1_sec / (64 * 3 * 60), 1);

    // Periodic tasks 0: every 36 timer ticks -> 102.4 kHz
    scheduler->ScheduleTask(SCHEDULER_TASK_AUX_1, 36_sec / 3686400ULL, 1);

    // PCM -> run at 44.3 kHz (higher than 44.1 kHz to create backpressure and
    // avoid underruns)
    scheduler->ScheduleTask(SCHEDULER_TASK_PCM,
                            1_sec / (socRev == 2 ? PCM_HZ_ENABLED : PCM_HZ_DISABLED), 1);

    if (deviceI2sConnected()) {
        // I2S -> run at 44.1 kHz
        scheduler->ScheduleTask(SCHEDULER_TASK_I2S, 1_sec / 44100, 1);
    }

    // Pump event queues: 30 Hz
    scheduler->ScheduleTask(SCHEDULER_TASK_AUX_2, 1_sec / 30, 1);
}

void SocPXA::SchedulePcmTask() { UpdateSchedulePcm(); }

void SocPXA::CycleBatch0() {
    pxaDmaPeriodic(dma);
    if (socRev == 2) pxaCifPeriodic(cif);
    pxaUartProcess(ffUart);
    if (hwUart) pxaUartProcess(hwUart);
    pxaUartProcess(stUart);
    pxaUartProcess(btUart);
    for (int i = 0; i < 3; i++) {
        if (ssp[i]) pxaSspPeriodic(ssp[i]);
    }
    devicePeriodic(dev, DEVICE_PERIODIC_TIER0);
}

bool SocPXA::Batch0Required() {
    if (!dev) return true;

    if (pxaDmaTaskRequired(dma)) return true;
    if (socRev == 2 && pxaCifTaskRequired(cif)) return true;

    for (int i = 0; i < 3; i++) {
        if (ssp[i] && pxaSspTaskRequired(ssp[i])) return true;
    }

    if (deviceTaskRequired(dev, DEVICE_PERIODIC_TIER0)) return true;

    if (pxaUartTaskRequired(ffUart) || pxaUartTaskRequired(stUart) || pxaUartTaskRequired(btUart))
        return true;

    if (hwUart && pxaUartTaskRequired(hwUart)) return true;

    return false;
}

void SocPXA::UpdateSchedulePcm() {
    // PXA270 AC-link clocks belong to the guest hardware. Host mute and
    // playback suspension affect output delivery, not FIFO/DMA progress.
    if (socRev == 2) {
        scheduler->EnsureTaskPeriod(SCHEDULER_TASK_PCM, 1_sec / PCM_HZ_ENABLED, 1);
        return;
    }
    const bool pcmActive = pcmEnabled || pcmInputEnabled;
    scheduler->ScheduleTask(SCHEDULER_TASK_PCM,
                            1_sec / (pcmActive ? PCM_HZ_ENABLED : PCM_HZ_DISABLED),
                            (pcmSuspended && !pcmInputEnabled) ? 0 : 1);
}

void SocPXA::RescheduleCB(void *ctx, uint32_t task) {
    auto *self = reinterpret_cast<SocPXA *>(ctx);

    switch (task) {
        case RESCHEDULE_TASK_TIMER:
            self->scheduler->RescheduleTaskAtLeast(SCHEDULER_TASK_TIMER, 1);
            cpuSetSlowPath(self->cpu, SLOW_PATH_REASON_RESCHEDULE);
            break;
        case RESCHEDULE_TASK_DEVICE_TIER0:
        case RESCHEDULE_TASK_SSP:
        case RESCHEDULE_TASK_UART:
        case RESCHEDULE_TASK_DMA:
        case RESCHEDULE_TASK_CIF:
            self->scheduler->RescheduleTask(SCHEDULER_TASK_AUX_1, 1);
            cpuSetSlowPath(self->cpu, SLOW_PATH_REASON_RESCHEDULE);
            break;
    }
}

uint64_t SocPXA::GetTimeCB(void *ctx) {
    return reinterpret_cast<SocPXA *>(ctx)->scheduler->GetTime();
}

template void SocGeneric<SocPXA>::Save<Savestate<ChunkType>>(Savestate<ChunkType> &savestate);
template void SocGeneric<SocPXA>::Save<SavestateProbe<ChunkType>>(
    SavestateProbe<ChunkType> &savestate);
