//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_RTC.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "savestate/savestateAll.h"
#include "timeutil.h"

#define PXA_RTC_BASE 0x40900000UL
#define PXA_RTC_SIZE 0x00001000UL

#define SAVESTATE_VERSION 5

namespace {
constexpr uint32_t kAlarmStatus = 0x2551;  // all alarms, excluding the 1-Hz flag
constexpr uint32_t kStatusFlags = 0x2553;
constexpr uint32_t kStopwatchPeriod = 32 * 60 * 60 * 100;

uint32_t stopwatchToHundredths(uint32_t value) {
    return ((((value >> 19) & 31) * 60 + ((value >> 13) & 63)) * 60 +
            ((value >> 7) & 63)) * 100 + (value & 127);
}

uint32_t hundredthsToStopwatch(uint32_t value) {
    const uint32_t hundredths = value % 100;
    value /= 100;
    const uint32_t seconds = value % 60;
    value /= 60;
    const uint32_t minutes = value % 60;
    return ((value / 60) << 19) | (minutes << 13) | (seconds << 7) | hundredths;
}

bool stopwatchAlarmValid(uint32_t value) {
    return ((value >> 19) & 31) < 24 && ((value >> 13) & 63) < 60 &&
           ((value >> 7) & 63) < 60 && (value & 127) < 100;
}

bool crossed(uint32_t oldValue, uint32_t target, uint32_t period, uint64_t ticks) {
    const uint32_t distance = (target + period - oldValue) % period;
    return ticks >= (distance ? distance : period);
}
}  // namespace

struct PxaRtc {
    struct PxaIc *ic;
    PxaRtcClockF clock;
    void *clockContext;
    PxaRtcWakeF wake;
    void *wakeContext;
    bool isPxa270;

    uint64_t lastAlarmCheck;
    uint32_t counterOffset;

    uint32_t RTAR;  // RTC alarm
    uint32_t RTTR;  // RTC trim - we ignore this alltogether
    uint16_t RTSR;  // RTC status
    uint32_t SWCR, SWAR1, SWAR2;
    uint16_t RTCPICR, PIAR;
    uint8_t millisecondPhase;
    uint32_t RDCR, RYCR, RDAR[2], RYAR[2];
    uint32_t pendingRYCR, pendingRYAR[2];
    bool pendingYear[3];
    uint64_t lastCalendarCheck;
    uint64_t trimAnchorHost, trimAnchorClock, trimFraction;
    uint64_t lastHzCheck;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version) {
        uint8_t lowStatus = RTSR;
        uint8_t highStatus = RTSR >> 8;
        if (version == 0) {
            uint32_t lastSeenTime = 0, RCNR = 0;
            chunkHelper.Do32(lastSeenTime).Do32(RCNR).Do32(RTAR).Do32(RTTR).Do8(lowStatus);
        } else {
            chunkHelper.Do32(RTAR).Do32(RTTR).Do8(lowStatus).Do64(lastAlarmCheck);
        }
        RTSR = lowStatus;
        if (version >= 2) chunkHelper.Do32(counterOffset);
        if (version >= 3) {
            chunkHelper.Do8(highStatus).Do32(SWCR).Do32(SWAR1).Do32(SWAR2)
                .Do16(RTCPICR).Do16(PIAR).Do8(millisecondPhase);
            RTSR |= static_cast<uint16_t>(highStatus) << 8;
        }
        if (version >= 4) {
            chunkHelper.Do32(RDCR).Do32(RYCR).DoBuffer32(RDAR, 2).DoBuffer32(RYAR, 2)
                .Do32(pendingRYCR).DoBuffer32(pendingRYAR, 2)
                .DoBool(pendingYear[0]).DoBool(pendingYear[1]).DoBool(pendingYear[2])
                .Do64(lastCalendarCheck);
        }
        if (version >= 5)
            chunkHelper.Do64(trimAnchorHost).Do64(trimAnchorClock).Do64(trimFraction)
                .Do64(lastHzCheck);
    }
};

static uint64_t pxaRtcNow(const PxaRtc *rtc) {
    return rtc->clock ? rtc->clock(rtc->clockContext) : palmEpochSeconds();
}

static void pxaRtcTrimRate(uint32_t trim, uint64_t &numerator, uint64_t &denominator) {
    const uint64_t divider = (trim & 0xffffu) + 1;
    const uint64_t deleted = (trim >> 16) & 1023;
    denominator = 1023 * divider * divider;
    numerator = (trim & 0xffffu) ? 32768 * (1023 * divider - deleted) : 0;
}

static uint64_t pxaRtcTrimmedClock(const PxaRtc *rtc, uint64_t now, uint64_t *fraction = nullptr) {
    if (!rtc->isPxa270) {
        if (fraction) *fraction = 0;
        return now;  // Preserve the existing PXA25x host-clock policy.
    }
    uint64_t numerator, denominator;
    pxaRtcTrimRate(rtc->RTTR, numerator, denominator);
    const __int128 elapsed = (__int128)now - rtc->trimAnchorHost;
    const __int128 scaled = elapsed * numerator + rtc->trimFraction;
    __int128 whole = scaled / denominator;
    __int128 remainder = scaled % denominator;
    if (remainder < 0) { remainder += denominator; --whole; }
    if (fraction) *fraction = static_cast<uint64_t>(remainder);
    return static_cast<uint64_t>((__int128)rtc->trimAnchorClock + whole);
}

static void pxaRtcChangeTrim(PxaRtc *rtc, uint64_t now, uint32_t trim) {
    uint64_t oldNumerator, oldDenominator, newNumerator, newDenominator, fraction;
    const uint64_t clock = pxaRtcTrimmedClock(rtc, now, &fraction);
    pxaRtcTrimRate(rtc->RTTR, oldNumerator, oldDenominator);
    pxaRtcTrimRate(trim, newNumerator, newDenominator);
    rtc->trimAnchorClock = clock;
    rtc->trimAnchorHost = now;
    rtc->trimFraction = (__uint128_t)fraction * newDenominator / oldDenominator;
    rtc->RTTR = trim & 0x83ffffffu;
}

static uint32_t pxaRtcCounter(const PxaRtc *rtc, uint64_t now) {
    return static_cast<uint32_t>(pxaRtcTrimmedClock(rtc, now)) + rtc->counterOffset;
}

static void pxaRtcPrvUpdateInterrupts(struct PxaRtc *rtc) {
    pxaIcInt(rtc->ic, PXA_I_RTC_ALM, !!(rtc->RTSR & kAlarmStatus));
    pxaIcInt(rtc->ic, PXA_I_RTC_HZ, !!(rtc->RTSR & 2));
}

static void pxaRtcPrvSignalMatch(struct PxaRtc *rtc) {
    if (rtc->wake) rtc->wake(rtc->wakeContext);
}

static unsigned pxaRtcDaysInMonth(unsigned year, unsigned month) {
    static constexpr uint8_t days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    return days[month] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

static bool pxaRtcCalendarMatchesDate(const PxaRtc *rtc, unsigned alarm) {
    const uint32_t yearReg = rtc->RYCR, alarmYear = rtc->RYAR[alarm];
    const unsigned year = (yearReg >> 9) & 4095, month = (yearReg >> 5) & 15;
    const unsigned day = yearReg & 31;
    const unsigned alarmYearValue = (alarmYear >> 9) & 4095;
    const unsigned alarmMonth = (alarmYear >> 5) & 15, alarmDay = alarmYear & 31;
    if ((alarmYearValue && alarmYearValue != year) || alarmMonth > 12 ||
        (alarmMonth && alarmMonth != month)) return false;

    // A valid day-of-month selects that day and ignores the weekday fields.
    if (alarmDay && alarmDay <= pxaRtcDaysInMonth(year, month)) return day == alarmDay;
    const unsigned alarmDow = (rtc->RDAR[alarm] >> 17) & 7;
    const unsigned alarmWom = (rtc->RDAR[alarm] >> 20) & 7;
    const unsigned dow = (rtc->RDCR >> 17) & 7, wom = (rtc->RDCR >> 20) & 7;
    if (alarmDow && alarmDow != dow) return false;
    if (alarmWom == 6) return wom == 1 || wom == 3;
    if (alarmWom == 7) return wom == 2 || wom == 4;
    return !alarmWom || alarmWom == wom;
}

static bool pxaRtcAlarmTime(const PxaRtc *rtc, unsigned alarm, unsigned &time) {
    const uint32_t reg = rtc->RDAR[alarm];
    const unsigned hour = (reg >> 12) & 31, minute = (reg >> 6) & 63, second = reg & 63;
    if (hour >= 24 || minute >= 60 || second >= 60 || ((rtc->RYAR[alarm] >> 5) & 15) > 12)
        return false;
    time = hour * 3600 + minute * 60 + second;
    return true;
}

static void pxaRtcCalendarMatch(PxaRtc *rtc, unsigned alarm) {
    pxaRtcPrvSignalMatch(rtc);
    if (rtc->RTSR & (1u << (5 + alarm * 2))) rtc->RTSR |= 1u << (4 + alarm * 2);
}

static void pxaRtcAdvanceCalendarDay(PxaRtc *rtc) {
    unsigned year = (rtc->RYCR >> 9) & 4095, month = (rtc->RYCR >> 5) & 15;
    unsigned day = rtc->RYCR & 31, dow = (rtc->RDCR >> 17) & 7;
    if (++day > pxaRtcDaysInMonth(year, month)) {
        day = 1;
        if (++month > 12) { month = 1; year = (year + 1) & 4095; }
    }
    dow = dow == 7 ? 1 : dow + 1;
    const unsigned wom = (day - 1) / 7 + 1;
    rtc->RYCR = (year << 9) | (month << 5) | day;
    rtc->RDCR = (wom << 20) | (dow << 17);
}

static void pxaRtcPrvUpdateCalendar(PxaRtc *rtc) {
    if (!rtc->isPxa270) return;
    const uint64_t now = pxaRtcNow(rtc);
    uint64_t remaining = now >= rtc->lastCalendarCheck
                             ? pxaRtcTrimmedClock(rtc, now) -
                                   pxaRtcTrimmedClock(rtc, rtc->lastCalendarCheck)
                             : 0;
    rtc->lastCalendarCheck = now;
    unsigned year = (rtc->RYCR >> 9) & 4095, month = (rtc->RYCR >> 5) & 15;
    unsigned day = rtc->RYCR & 31, dow = (rtc->RDCR >> 17) & 7;
    unsigned hour = (rtc->RDCR >> 12) & 31, minute = (rtc->RDCR >> 6) & 63;
    unsigned second = rtc->RDCR & 63;
    if (!remaining || !day || day > pxaRtcDaysInMonth(year, month) || !dow ||
        hour >= 24 || minute >= 60 || second >= 60) return;  // invalid writes are unspecified

    unsigned alarmTime[2];
    bool done[2] = {!pxaRtcAlarmTime(rtc, 0, alarmTime[0]),
                    !pxaRtcAlarmTime(rtc, 1, alarmTime[1])};
    unsigned time = hour * 3600 + minute * 60 + second;
    // 4096 Gregorian years repeat all year/month/day fields. Skip complete
    // cycles once both alarm outcomes for this elapsed interval are known.
    constexpr uint64_t cycleDays = 4096ull * 365 + 994;
    constexpr uint64_t cycleSeconds = cycleDays * 86400;
    while (remaining) {
        if (done[0] && done[1] && remaining >= cycleSeconds) {
            const uint64_t cycles = remaining / cycleSeconds;
            const unsigned shift = ((cycles % 7) * (cycleDays % 7)) % 7;
            dow = (dow - 1 + shift) % 7 + 1;
            rtc->RDCR = (rtc->RDCR & ~(7u << 17)) | (dow << 17);
            remaining %= cycleSeconds;
        }
        if (!remaining) break;
        const unsigned step = remaining < 86400 - time ? remaining : 86400 - time;
        for (unsigned i = 0; i < 2; ++i) {
            if (!done[i] && alarmTime[i] > time && alarmTime[i] <= time + step &&
                pxaRtcCalendarMatchesDate(rtc, i)) {
                pxaRtcCalendarMatch(rtc, i);
                done[i] = true;
            }
        }
        time += step;
        remaining -= step;
        if (time == 86400) {
            time = 0;
            pxaRtcAdvanceCalendarDay(rtc);
            dow = (rtc->RDCR >> 17) & 7;
            for (unsigned i = 0; i < 2; ++i) {
                if (!done[i] && alarmTime[i] == 0 && pxaRtcCalendarMatchesDate(rtc, i)) {
                    pxaRtcCalendarMatch(rtc, i);
                    done[i] = true;
                }
            }
        }
    }
    rtc->RDCR = (rtc->RDCR & ~0x1ffffu) | ((time / 3600) << 12) |
                (((time / 60) % 60) << 6) | (time % 60);
    pxaRtcPrvUpdateInterrupts(rtc);
}

static void pxaRtcPrvUpdateAlarm(struct PxaRtc *rtc) {
    const uint64_t now = pxaRtcNow(rtc);
    if (now >= rtc->lastAlarmCheck) {
        const uint32_t previous = pxaRtcCounter(rtc, rtc->lastAlarmCheck);
        const uint32_t distance32 = rtc->RTAR - previous;
        const uint64_t distance = distance32 ? distance32 : (1ULL << 32);
        const uint64_t elapsed = pxaRtcTrimmedClock(rtc, now) -
                                 pxaRtcTrimmedClock(rtc, rtc->lastAlarmCheck);
        if (elapsed >= distance) {
            pxaRtcPrvSignalMatch(rtc);
            if (rtc->RTSR & 0x04) rtc->RTSR |= 1;
        }
    }
    // A backwards wall-clock adjustment rebases the check instead of looking
    // like a nearly 2^32-second forward jump.
    rtc->lastAlarmCheck = now;

    pxaRtcPrvUpdateInterrupts(rtc);
}

static void pxaRtcTickHz(struct PxaRtc *rtc) {
    if (rtc->RTSR & 0x8)  // send HZ interrupt
        rtc->RTSR |= 2;

    pxaIcInt(rtc->ic, PXA_I_RTC_HZ, !!(rtc->RTSR & 2));
}

static bool pxaRtcPrvMemAccessF(void *userData, uint32_t pa, uint_fast8_t size, bool write,
                                void *buf) {
    struct PxaRtc *rtc = (struct PxaRtc *)userData;
    uint32_t val = 0;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    pa = (pa - PXA_RTC_BASE) >> 2;
    if (rtc->isPxa270 && pa >= 4 && pa <= 9) pxaRtcPrvUpdateCalendar(rtc);

    if (write) {
        val = *(uint32_t *)buf;

        switch (pa) {
            case 0:
                rtc->counterOffset = val - static_cast<uint32_t>(
                    pxaRtcTrimmedClock(rtc, pxaRtcNow(rtc)));
                rtc->lastAlarmCheck = pxaRtcNow(rtc);
                if ((rtc->RTSR & 0x04) && val == rtc->RTAR) rtc->RTSR |= 1;
                pxaRtcPrvUpdateInterrupts(rtc);
                break;

            case 1:
                rtc->RTAR = val;
                rtc->lastAlarmCheck = pxaRtcNow(rtc);
                if ((rtc->RTSR & 0x04) && pxaRtcCounter(rtc, rtc->lastAlarmCheck) == val)
                    rtc->RTSR |= 1;
                pxaRtcPrvUpdateInterrupts(rtc);

                break;

            case 2:
                {
                    const uint32_t flags = rtc->isPxa270 ? kStatusFlags : 3;
                    const uint32_t mask = rtc->isPxa270 ? 0xffff : 0xff;
                    rtc->RTSR = (val & mask & ~flags) | (rtc->RTSR & ~val & flags);
                }
                pxaRtcPrvUpdateInterrupts(rtc);

                break;

            case 3:
                if (!(rtc->RTTR & 0x80000000UL)) {
                    if (!rtc->isPxa270) {
                        rtc->RTTR = val;
                        break;
                    }
                    pxaRtcPrvUpdateAlarm(rtc);
                    pxaRtcPrvUpdateCalendar(rtc);
                    const uint64_t now = pxaRtcNow(rtc);
                    if (now >= rtc->lastHzCheck && pxaRtcTrimmedClock(rtc, now) !=
                                                        pxaRtcTrimmedClock(rtc, rtc->lastHzCheck))
                        pxaRtcTickHz(rtc);
                    rtc->lastHzCheck = now;
                    pxaRtcChangeTrim(rtc, now, val);
                }
                break;

            case 4:  // Day write commits any staged year write.
                if (rtc->isPxa270) {
                    rtc->RDCR = val & 0x7fffff;
                    if (rtc->pendingYear[0]) rtc->RYCR = rtc->pendingRYCR;
                    rtc->pendingYear[0] = false;
                }
                break;
            case 5:
                if (rtc->isPxa270) {
                    rtc->pendingRYCR = val & 0x1fffff;
                    rtc->pendingYear[0] = true;
                }
                break;
            case 6:
            case 8: {
                const unsigned alarm = (pa - 6) / 2;
                if (rtc->isPxa270) {
                    rtc->RDAR[alarm] = val & 0x7fffff;
                    if (rtc->pendingYear[alarm + 1]) rtc->RYAR[alarm] = rtc->pendingRYAR[alarm];
                    rtc->pendingYear[alarm + 1] = false;
                }
                break;
            }
            case 7:
            case 9: {
                const unsigned alarm = (pa - 7) / 2;
                if (rtc->isPxa270) {
                    rtc->pendingRYAR[alarm] = val & 0x1fffff;
                    rtc->pendingYear[alarm + 1] = true;
                }
                break;
            }

            case 10:  // Stopwatch counter
                if (rtc->isPxa270) rtc->SWCR = val & 0xffffff;
                break;
            case 11:  // Writing alarm 1 starts a fresh stopwatch session.
                if (rtc->isPxa270) { rtc->SWAR1 = val & 0xffffff; rtc->SWCR = 0; }
                break;
            case 12:
                if (rtc->isPxa270) rtc->SWAR2 = val & 0xffffff;
                break;
            case 13:
                if (rtc->isPxa270) rtc->RTCPICR = val & 0xffff;
                break;
            case 14:
                if (rtc->isPxa270) { rtc->PIAR = val & 0xffff; rtc->RTCPICR = 0; }
                break;
        }
    } else {
        switch (pa) {
            case 0:
                val = pxaRtcCounter(rtc, pxaRtcNow(rtc));
                break;

            case 1:
                val = rtc->RTAR;
                break;

            case 2:
                val = rtc->RTSR;
                break;

            case 3:
                val = rtc->RTTR;
                break;
            case 4:
                if (rtc->isPxa270) val = rtc->RDCR;
                break;
            case 5:
                if (rtc->isPxa270) val = rtc->RYCR;
                break;
            case 6:
            case 8:
                if (rtc->isPxa270) val = rtc->RDAR[(pa - 6) / 2];
                break;
            case 7:
            case 9:
                if (rtc->isPxa270) val = rtc->RYAR[(pa - 7) / 2];
                break;
            case 10:
                if (rtc->isPxa270) val = rtc->SWCR;
                break;
            case 11:
                if (rtc->isPxa270) val = rtc->SWAR1;
                break;
            case 12:
                if (rtc->isPxa270) val = rtc->SWAR2;
                break;
            case 13:
                if (rtc->isPxa270) val = rtc->RTCPICR;
                break;
            case 14:
                if (rtc->isPxa270) val = rtc->PIAR;
                break;
        }
        *(uint32_t *)buf = val;
    }

    return true;
}

struct PxaRtc *pxaRtcInit(struct ArmMem *physMem, struct PxaIc *ic, PxaRtcClockF clock,
                         void *clockContext, bool isPxa270) {
    struct PxaRtc *rtc = (struct PxaRtc *)malloc(sizeof(*rtc));

    if (!rtc) ERR("cannot alloc RTC");

    memset(rtc, 0, sizeof(*rtc));
    rtc->ic = ic;
    rtc->clock = clock;
    rtc->clockContext = clockContext;
    rtc->isPxa270 = isPxa270;
    rtc->lastAlarmCheck = pxaRtcNow(rtc);
    rtc->lastCalendarCheck = rtc->lastAlarmCheck;
    rtc->lastHzCheck = rtc->lastAlarmCheck;
    rtc->RTTR = 0x7FFF;  // nice default value
    rtc->RDCR = (1u << 20) | (7u << 17);  // Saturday, January 1, 2000
    rtc->RYCR = (2000u << 9) | (1u << 5) | 1;

    if (!memRegionAdd(physMem, PXA_RTC_BASE, PXA_RTC_SIZE, pxaRtcPrvMemAccessF, rtc))
        ERR("cannot add RTC to MEM\n");

    return rtc;
}

void pxaRtcTick(struct PxaRtc *rtc) {
    pxaRtcPrvUpdateAlarm(rtc);
    const uint64_t now = pxaRtcNow(rtc);
    if (!rtc->isPxa270 ||
        (now >= rtc->lastHzCheck && pxaRtcTrimmedClock(rtc, now) !=
                                      pxaRtcTrimmedClock(rtc, rtc->lastHzCheck)))
        pxaRtcTickHz(rtc);
    rtc->lastHzCheck = now;
    pxaRtcPrvUpdateCalendar(rtc);
}

void pxaRtcClearAlarmStatus(struct PxaRtc *rtc) {
    rtc->RTSR &= ~kAlarmStatus;
    pxaRtcPrvUpdateInterrupts(rtc);
}

void pxaRtcSetWakeCallback(struct PxaRtc *rtc, PxaRtcWakeF callback, void *context) {
    rtc->wake = callback;
    rtc->wakeContext = context;
}

uint32_t pxaRtcTrim(const struct PxaRtc *rtc) { return rtc->RTTR; }

void pxaRtcWatchdogReset(struct PxaRtc *rtc, uint32_t retainedTrim) {
    const uint64_t now = pxaRtcNow(rtc);
    pxaRtcChangeTrim(rtc, now, retainedTrim);
    rtc->counterOffset = 0u - static_cast<uint32_t>(pxaRtcTrimmedClock(rtc, now));
    rtc->lastAlarmCheck = rtc->lastCalendarCheck = rtc->lastHzCheck = now;
}

void pxaRtcTickMs(struct PxaRtc *rtc, uint32_t milliseconds) {
    if (!rtc->isPxa270 || !milliseconds) return;

    if (rtc->RTSR & (1u << 15)) {
        const uint32_t current = rtc->RTCPICR;
        if (rtc->PIAR && crossed(current, rtc->PIAR, 65536, milliseconds)) {
            pxaRtcPrvSignalMatch(rtc);
            if (rtc->RTSR & (1u << 14)) {
                rtc->RTSR |= 1u << 13;
                uint32_t distance = (rtc->PIAR + 65536u - current) & 0xffff;
                if (!distance) distance = 65536;
                rtc->RTCPICR = (milliseconds - distance) % rtc->PIAR;
            } else {
                rtc->RTCPICR = current + milliseconds;
            }
        } else {
            rtc->RTCPICR = current + milliseconds;
        }
    }

    const uint64_t phasedMs = (uint64_t)rtc->millisecondPhase + milliseconds;
    const uint64_t stopwatchTicks = phasedMs / 10;
    rtc->millisecondPhase = phasedMs % 10;
    if ((rtc->RTSR & (1u << 12)) && stopwatchTicks) {
        const uint32_t current = stopwatchToHundredths(rtc->SWCR) % kStopwatchPeriod;
        const uint32_t alarms[] = {rtc->SWAR1, rtc->SWAR2};
        for (unsigned i = 0; i < 2; ++i) {
            if (stopwatchAlarmValid(alarms[i]) &&
                crossed(current, stopwatchToHundredths(alarms[i]), kStopwatchPeriod,
                        stopwatchTicks)) {
                pxaRtcPrvSignalMatch(rtc);
                if (rtc->RTSR & (1u << (9 + 2 * i))) rtc->RTSR |= 1u << (8 + 2 * i);
            }
        }
        rtc->SWCR = hundredthsToStopwatch((current + stopwatchTicks) % kStopwatchPeriod);
    }

    pxaRtcPrvUpdateInterrupts(rtc);
}

template <typename T>
void pxaRtcSave(struct PxaRtc *rtc, T &savestate) {
    auto chunk = savestate.GetChunk(ChunkType::pxaRtc, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    rtc->DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void pxaRtcLoad(struct PxaRtc *rtc, T &loader) {
    uint32_t gotVersion;
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaRtc, SAVESTATE_VERSION, "pxa rtc", gotVersion);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    rtc->DoSaveLoad(helper, gotVersion);

    if (gotVersion < 2) rtc->counterOffset = 0;
    if (gotVersion < 3) {
        rtc->SWCR = rtc->SWAR1 = rtc->SWAR2 = 0;
        rtc->RTCPICR = rtc->PIAR = 0;
        rtc->millisecondPhase = 0;
    }
    if (gotVersion < 4) {
        rtc->RDCR = (1u << 20) | (7u << 17);
        rtc->RYCR = (2000u << 9) | (1u << 5) | 1;
        rtc->RDAR[0] = rtc->RDAR[1] = rtc->RYAR[0] = rtc->RYAR[1] = 0;
        rtc->pendingRYCR = rtc->pendingRYAR[0] = rtc->pendingRYAR[1] = 0;
        rtc->pendingYear[0] = rtc->pendingYear[1] = rtc->pendingYear[2] = false;
        rtc->lastCalendarCheck = pxaRtcNow(rtc);
    }
    if (gotVersion < 5) {
        rtc->trimAnchorHost = rtc->trimAnchorClock = pxaRtcNow(rtc);
        rtc->trimFraction = 0;
        rtc->lastHzCheck = rtc->trimAnchorHost;
    }
    if (gotVersion == 0) rtc->lastAlarmCheck = pxaRtcNow(rtc);
    pxaRtcPrvUpdateInterrupts(rtc);
}

template void pxaRtcSave<Savestate<ChunkType>>(PxaRtc *rtc, Savestate<ChunkType> &savestate);
template void pxaRtcSave<SavestateProbe<ChunkType>>(PxaRtc *rtc,
                                                    SavestateProbe<ChunkType> &savestate);
template void pxaRtcLoad<SavestateLoader<ChunkType>>(PxaRtc *rtc,
                                                     SavestateLoader<ChunkType> &loader);
