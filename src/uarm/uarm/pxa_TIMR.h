//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _PXA_TIMR_H_
#define _PXA_TIMR_H_

#include <cstdint>

#include "CPU.h"
#include "mem.h"
#include "pxa_IC.h"
#include "reschedule.h"

struct PxaTimr;
struct PxaGpio;

struct PxaTimr* pxaTimrInit(struct ArmMem* physMem, struct PxaIc* ic, bool pxa270);

void pxaTimrTick(struct PxaTimr* timr, uint32_t batchedClocks);
// CRES encodings: 5 = CLK_EXT, 6..8 = SSP1..3 frame, 9 = UDC frame.
void pxaTimrClockEvent(struct PxaTimr* timr, uint_fast8_t source, uint32_t events = 1);
void pxaTimrExternalSync(struct PxaTimr* timr, uint_fast8_t input);
void pxaTimrSetReschedule(struct PxaTimr* timr, struct Reschedule reschedule);
void pxaTimrSetGpio(struct PxaTimr* timr, struct PxaGpio* gpio);
bool pxaTimrOutputLevel(const struct PxaTimr* timr, uint_fast8_t output);
bool pxaTimrTakeWatchdogReset(struct PxaTimr* timr);

uint32_t pxaTimrTicksToNextInterrupt(struct PxaTimr* timr);

void pxaTimrSuspendInterrupts(struct PxaTimr* timr, bool suspendInterrupts);

template <typename T>
void pxaTimrSave(struct PxaTimr* timr, T& savestate);

template <typename T>
void pxaTimrLoad(struct PxaTimr* timr, T& loader);

#endif  // _PXA_TIMR_H_
