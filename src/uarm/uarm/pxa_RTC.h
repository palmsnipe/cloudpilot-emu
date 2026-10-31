//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _PXA_RTC_H_
#define _PXA_RTC_H_

#include "CPU.h"
#include "mem.h"
#include "pxa_IC.h"

struct PxaRtc;
using PxaRtcClockF = uint64_t (*)(void* context);
using PxaRtcWakeF = void (*)(void* context);

struct PxaRtc* pxaRtcInit(struct ArmMem* physMem, struct PxaIc* ic,
                          PxaRtcClockF clock = nullptr, void* clockContext = nullptr,
                          bool isPxa270 = false);

void pxaRtcTick(struct PxaRtc* rtc);
void pxaRtcTickMs(struct PxaRtc* rtc, uint32_t milliseconds);
void pxaRtcClearAlarmStatus(struct PxaRtc* rtc);

void pxaRtcSetWakeCallback(struct PxaRtc* rtc, PxaRtcWakeF callback, void* context);
uint32_t pxaRtcTrim(const struct PxaRtc* rtc);
void pxaRtcWatchdogReset(struct PxaRtc* rtc, uint32_t retainedTrim);

template <typename T>
void pxaRtcSave(struct PxaRtc* rtc, T& savestate);

template <typename T>
void pxaRtcLoad(struct PxaRtc* rtc, T& loader);

#endif
