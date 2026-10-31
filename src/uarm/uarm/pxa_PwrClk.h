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
    bool sleepReceiverHold;
};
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
