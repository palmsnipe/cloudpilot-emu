//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _PXA_PWR_CLK_H_
#define _PXA_PWR_CLK_H_

#include "CPU.h"
#include "mem.h"

class SoC;
struct PxaPwrClk;
struct PxaPwrClkRetained {
    uint32_t cccr, cken, oscc, pmcr, pssr, pspr, pwer, prer, pfer, pedr, pcfr;
    uint32_t pslr, pstr, pucr, pkwr, pksr, rcsr, pvcr, pcmd[32];
    bool sleepReceiverHold, turbo;
};
// Physical pins default to inactive; board glue supplies levels explicitly.
// Deadlines are absolute emulated nanoseconds, rebased across reset.
struct PxaPowerInputs {
    uint64_t deadline = UINT64_MAX;
    // GPIO phases: 0 idle, 1 wake qualification, 2 reset qualification,
    // 3 reset hold, 4 waiting for stable supplies.
    uint8_t gpioPhase = 0, faults = 0, handledFaults = 0, pendingFaults = 0;
    bool gpioAsserted = false, gpioArmed = true, suppliesStable = true;
    bool frequencyChange = false, gpioResetPending = false, gpioSleepOrigin = false;
    bool faultDeepSleep = false, gpioLowPowerOrigin = false, vddWakeGuard = false;
};
void pxaPwrClkSetGpioReset(struct PxaPwrClk*, bool asserted);
void pxaPwrClkSetFaultInputs(struct PxaPwrClk*, bool batteryAsserted, bool vddAsserted);
void pxaPwrClkSetSuppliesStable(struct PxaPwrClk*, bool stable);
void pxaPwrClkSetFrequencyChange(struct PxaPwrClk*, bool active);
void pxaPwrClkProcessInputs(struct PxaPwrClk*);
uint64_t pxaPwrClkNextInputEvent(const struct PxaPwrClk*);
bool pxaPwrClkCpuHeld(const struct PxaPwrClk*);
bool pxaPwrClkCanWake(const struct PxaPwrClk*);
bool pxaPwrClkGpioResetEnabled(const struct PxaPwrClk*);
bool pxaPwrClkGpioResetAsserted(const struct PxaPwrClk*);
PxaPowerInputs pxaPwrClkCaptureInputs(const struct PxaPwrClk*);
void pxaPwrClkRestoreInputs(struct PxaPwrClk*, PxaPowerInputs, uint64_t oldTime);
void pxaPwrClkRestoreGpioReset(struct PxaPwrClk*, const PxaPwrClkRetained&);
struct PxaIc;
struct PxaGpio;

uint32_t pxaPwrClkResetStatus(struct PxaPwrClk *pc);
void pxaPwrClkSetResetStatus(struct PxaPwrClk *pc, uint32_t status);
uint8_t pxaPwrClkLowPowerMode(const struct PxaPwrClk *pc);
uint32_t pxaPwrClkLowPowerConfig(const struct PxaPwrClk *pc);
uint8_t pxaPwrClkWake(struct PxaPwrClk *pc);
bool pxaPwrClkSleepResetPending(const struct PxaPwrClk *pc);
PxaPwrClkRetained pxaPwrClkCaptureRetained(const struct PxaPwrClk *pc);
void pxaPwrClkRestoreRetained(struct PxaPwrClk *pc, const PxaPwrClkRetained &state);
void pxaPwrClkResetStandbyPi(struct PxaPwrClk *pc);
bool pxaPwrClkGpioReceiversEnabled(const struct PxaPwrClk* pc);
void pxaPwrClkRestoreLegacyGpioHold(struct PxaPwrClk* pc);

struct PxaPwrClk* pxaPwrClkInit(struct ArmCpu* cpu, struct ArmMem* physMem, class SoC* soc,
                                bool isPXA270, struct PxaIc* ic = nullptr);

void pxaPwrClkAccountInstruction(struct PxaPwrClk* pc);
void pxaPwrClkSetGpio(struct PxaPwrClk* pc, struct PxaGpio* gpio);
void pxaPwrClkCheckKeyboardWake(struct PxaPwrClk* pc);
void pxaPwrClkRtcMatch(struct PxaPwrClk* pc);
void pxaPwrClkPiInterrupt(struct PxaPwrClk* pc, uint8_t source);
void pxaPwrClkGpioEdge(struct PxaPwrClk* pc, uint32_t pin, bool rising);

void pxaPwrClkReset(struct PxaPwrClk* pc);

template <typename T>
void pxaPwrClkSave(struct PxaPwrClk* pc, T& savestate);

template <typename T>
void pxaPwrClkLoad(struct PxaPwrClk* pc, T& loader);

#endif
