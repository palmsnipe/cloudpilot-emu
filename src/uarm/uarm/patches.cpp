#include "patches.h"

#include <cstdio>
#include <cstdlib>

#include "CPU.h"
#include "SoC.h"
#include "palm_pxa_touch.h"
#include "syscall.h"
#include "syscall_dispatch.h"
#include "system_state.h"

#pragma GCC diagnostic ignored "-Wmultichar"

struct PatchContext {
    struct ArmCpu* cpu;
    struct SyscallDispatch* sd;
    struct SystemState* systemState;
    enum DeviceType5 deviceType;
    SoC* soc;
};

enum {
    orientationUser = 0,
    orientationPortrait = 1,
    orientationLandscape = 2,
    orientationReversePortrait = 3,
    orientationReverseLandscape = 4,
};

static bool isValidPenCoordinate(int16_t coordinate) {
    return coordinate != -1 && coordinate != 0x3fff;
}

static void penPortraitToCurrentOrientation(const struct PatchContext* patchContext, int16_t* x,
                                            int16_t* y) {
    if (patchContext->deviceType != deviceTypeTX || !isValidPenCoordinate(*x) ||
        !isValidPenCoordinate(*y))
        return;

    const int16_t portraitX = *x;
    const int16_t portraitY = *y;

    switch (systemStateGetOrientation(patchContext->systemState)) {
        case orientationLandscape:
            *x = portraitY;
            *y = 319 - portraitX;
            break;

        case orientationReversePortrait:
            *x = 319 - portraitX;
            *y = 479 - portraitY;
            break;

        case orientationReverseLandscape:
            *x = 479 - portraitY;
            *y = portraitX;
            break;
    }
}

static void penCurrentOrientationToPortrait(const struct PatchContext* patchContext, int16_t* x,
                                            int16_t* y) {
    if (patchContext->deviceType != deviceTypeTX || !isValidPenCoordinate(*x) ||
        !isValidPenCoordinate(*y))
        return;

    const int16_t orientedX = *x;
    const int16_t orientedY = *y;

    switch (systemStateGetOrientation(patchContext->systemState)) {
        case orientationLandscape:
            *x = 319 - orientedY;
            *y = orientedX;
            break;

        case orientationReversePortrait:
            *x = 319 - orientedX;
            *y = 479 - orientedY;
            break;

        case orientationReverseLandscape:
            *x = orientedY;
            *y = 479 - orientedX;
            break;
    }
}

static bool headpatch_SysSetAutoOffTime(void* ctx, uint32_t syscall, uint32_t* registers) {
    registers[0] = 0;

    return true;
}

// The ROM's system-sound path can stall control tracking after a pen release.
// Play through the codec and delay only the calling task for alarms.
static bool headpatch_SndPlaySystemSound(void* ctx, uint32_t syscall, uint32_t* registers) {
    const auto* patchContext = reinterpret_cast<PatchContext*>(ctx);
    if (patchContext->deviceType != deviceTypeZire72 && patchContext->deviceType != deviceTypeTX)
        return true;

    const uint32_t delayTicks = patchContext->soc->PlaySystemSound(registers[0]);
    if (delayTicks) {
        // Run the guest's task delay with the original return address. This
        // suspends only the calling Palm OS task while the emulator and other
        // tasks continue to service audio and touch.
        uint32_t table = 0, entry = 0;
        if (cpuMemOpExternal(patchContext->cpu, &table,
                             registers[9] - (SYSCALL_SYS_TASK_DELAY >> 12), 4, false) &&
            cpuMemOpExternal(patchContext->cpu, &entry,
                             table + (SYSCALL_SYS_TASK_DELAY & 0xfff), 4, false) && entry) {
            registers[0] = delayTicks;
            cpuSetReg(patchContext->cpu, 15, entry);
            return true;
        }
        fprintf(stderr, "unable to find Palm OS task delay for system alarm\n");
    }
    registers[0] = 0;
    return false;
}

// Palm's MIDI fallback and simple sound commands drive these HAL calls with a
// frequency, 0..64 amplitude and duration in milliseconds. A negative duration
// plays until HALSoundOff; the guest remains responsible for MIDI sequencing.
static bool headpatch_HALSoundPlay(void* ctx, uint32_t syscall, uint32_t* registers) {
    const auto* patchContext = reinterpret_cast<PatchContext*>(ctx);
    if (patchContext->deviceType != deviceTypeZire72 && patchContext->deviceType != deviceTypeTX)
        return true;

    const int32_t durationMs = static_cast<int32_t>(registers[2]);
    if (!durationMs) {
        registers[0] = 0x0801;  // sndErrBadParam
    } else {
        patchContext->soc->PlaySimpleSound(registers[0], registers[1], durationMs);
        registers[0] = 0;
    }
    return false;
}

static bool headpatch_HALSoundOff(void* ctx, uint32_t syscall, uint32_t* registers) {
    const auto* patchContext = reinterpret_cast<PatchContext*>(ctx);
    if (patchContext->deviceType != deviceTypeZire72 && patchContext->deviceType != deviceTypeTX)
        return true;

    patchContext->soc->StopSimpleSound();
    registers[0] = 0;
    return false;
}

static bool headpatch_PenRawToScreen(void* ctx, uint32_t syscall, uint32_t* registers) {
    struct PatchContext* patchContext = reinterpret_cast<PatchContext*>(ctx);
    const uint32_t pointP = registers[0];
    int16_t x, y;

    cpuMemOpExternal(patchContext->cpu, &x, pointP, 2, false);
    cpuMemOpExternal(patchContext->cpu, &y, pointP + 2, 2, false);
    if (patchContext->deviceType == deviceTypeZire72 ||
        patchContext->deviceType == deviceTypeTX) {
        if (x != -1 && x != 0x3fff) x = (3775 - x) / 9;
        if (y != -1 && y != 0x3fff) y = palmPxaTouchRawToScreenY(patchContext->deviceType, y);
    } else {
        if (x != -1 && x != 0x3fff) x = (x - 280) / 10;
        if (y != -1 && y != 0x3fff) y = (y - 210) / 7;
    }

    penPortraitToCurrentOrientation(patchContext, &x, &y);

    cpuMemOpExternal(patchContext->cpu, &x, pointP, 2, true);
    cpuMemOpExternal(patchContext->cpu, &y, pointP + 2, 2, true);
    registers[0] = 0;

    return false;
}

static bool headpatch_PenScreenToRaw(void* ctx, uint32_t syscall, uint32_t* registers) {
    struct PatchContext* patchContext = reinterpret_cast<PatchContext*>(ctx);
    const uint32_t pointP = registers[0];
    int16_t x, y;

    cpuMemOpExternal(patchContext->cpu, &x, pointP, 2, false);
    cpuMemOpExternal(patchContext->cpu, &y, pointP + 2, 2, false);

    penCurrentOrientationToPortrait(patchContext, &x, &y);

    if (patchContext->deviceType == deviceTypeZire72 ||
        patchContext->deviceType == deviceTypeTX) {
        if (x != -1 && x != 0x3fff) x = 3775 - x * 9;
        if (y != -1 && y != 0x3fff) y = palmPxaTouchScreenToRawY(patchContext->deviceType, y);
    } else {
        if (x != -1 && x != 0x3fff) x = 280 + x * 10;
        if (y != -1 && y != 0x3fff) y = 210 + y * 7;
    }

    cpuMemOpExternal(patchContext->cpu, &x, pointP, 2, true);
    cpuMemOpExternal(patchContext->cpu, &y, pointP + 2, 2, true);
    registers[0] = 0;

    return false;
}

static void tailpatch_SysSetOrientation(void* ctx, uint32_t syscall,
                                        const uint32_t* registersAtInvocation,
                                        uint32_t* registers) {
    struct PatchContext* patchContext = reinterpret_cast<PatchContext*>(ctx);
    const uint16_t orientation = registersAtInvocation[0];

    if (registers[0] == 0 && patchContext->deviceType == deviceTypeTX &&
        orientation != orientationUser &&
        orientation <= orientationReverseLandscape)
        systemStateSetOrientation(patchContext->systemState, orientation);
}

static void tailpatch_SysGetOrientation(void* ctx, uint32_t syscall,
                                        const uint32_t* registersAtInvocation,
                                        uint32_t* registers) {
    struct PatchContext* patchContext = reinterpret_cast<PatchContext*>(ctx);
    const uint16_t orientation = registers[0];

    if (patchContext->deviceType == deviceTypeTX && orientation >= orientationPortrait &&
        orientation <= orientationReverseLandscape)
        systemStateSetOrientation(patchContext->systemState, orientation);
}

static bool headpatch_SysSleep(void* ctx, uint32_t syscall, uint32_t* registers) {
    printf("sys sleep aborted\n");
    registers[0] = 0;

    return false;
}

static bool writeKeyEvent(struct PatchContext* patchContext, uint32_t eventP, uint16_t key) {
    uint8_t event[24] = {0};
    event[0] = 4;  // keyDownEvent
    event[8] = key;
    event[9] = key >> 8;
    for (size_t i = 0; i < sizeof(event); ++i)
        if (!cpuMemOpExternal(patchContext->cpu, &event[i], eventP + i, 1, true)) return false;

    return true;
}

static bool headpatch_EvtGetSysEvent(void* ctx, uint32_t syscall, uint32_t* registers) {
    struct PatchContext* patchContext = reinterpret_cast<PatchContext*>(ctx);
    uint16_t key;
    if (registers[0] && syscallDispatchTakeNativeKey(patchContext->sd, &key) &&
        writeKeyEvent(patchContext, registers[0], key))
        return false;

    if (patchContext->deviceType == deviceTypeZire72 ||
        patchContext->deviceType == deviceTypeTX) {
        const int32_t timeout = registers[1];
        if (timeout < 0 || timeout > 2) registers[1] = 2;
    }
    return true;
}

static void tailpatch_uiInitialize(void* ctx, uint32_t syscall,
                                   const uint32_t* registersAtinvocation, uint32_t* registers) {
    struct PatchContext* patchContext = reinterpret_cast<PatchContext*>(ctx);
    systemStateSetUiInitialized(patchContext->systemState, true);

    registers[13] -= 4;
    const uint32_t versionP = registers[13];

    if (syscall_FtrGet(patchContext->sd, SC_EXECUTE_PURE, 'psys', 1, versionP) != 0) {
        printf("failed to get OS version\n");
    } else {
        uint32_t version;

        if (!cpuMemOpExternal(patchContext->cpu, &version, versionP, 4, false)) {
            printf("failed to dereference OS version pointer\n");
        } else {
            systemStateSetOsVersion(patchContext->systemState, version);
        }
    }

    if (syscall_FtrSet(patchContext->sd, SC_EXECUTE_PURE, 'cldp', 0, 0x20150103) != 0) {
        printf("failed to set feature cldp\n");
    }

    if (syscall_FtrSet(patchContext->sd, SC_EXECUTE_PURE, 'uarm', 0, 0x19800819) != 0) {
        printf("failed to set feature uarm\n");
    }

    printf("UI initialized\n");

    registers[13] += 4;
}

struct PatchContext* registerPatches(struct PatchDispatch* patchDispatch,
                                     struct SyscallDispatch* syscallDispatch, struct ArmCpu* cpu,
                                     struct SystemState* systemState,
                                     enum DeviceType5 deviceType, SoC* soc, uint32_t features) {
    struct PatchContext* ctx = (struct PatchContext*)malloc(sizeof(struct PatchContext));
    ctx->cpu = cpu;
    ctx->sd = syscallDispatch;
    ctx->systemState = systemState;
    ctx->deviceType = deviceType;
    ctx->soc = soc;

    if (features & PATCH_FEATURE_NO_SLEEP) {
        patchDispatchAddPatch(patchDispatch, SYSCALL_SYS_SET_AUTO_OFF_TIME,
                              headpatch_SysSetAutoOffTime, NULL, ctx);

        patchDispatchAddPatch(patchDispatch, SYSCALL_SYS_SLEEP, headpatch_SysSleep, NULL, ctx);
    }

    if (features & PATCH_FEATURE_TOUCH_TRANSLATION) {
        patchDispatchAddPatch(patchDispatch, SYSCALL_HAL_PEN_RAW_TO_SCREEN,
                              headpatch_PenRawToScreen, NULL, ctx);

        patchDispatchAddPatch(patchDispatch, SYSCALL_HAL_PEN_SCREEN_TO_RAW,
                              headpatch_PenScreenToRaw, NULL, ctx);
    }

    patchDispatchAddPatch(patchDispatch, SYSCALL_SND_PLAY_SYSTEM_SOUND,
                          headpatch_SndPlaySystemSound, NULL, ctx);
    patchDispatchAddPatch(patchDispatch, SYSCALL_HAL_SOUND_PLAY, headpatch_HALSoundPlay, NULL, ctx);
    patchDispatchAddPatch(patchDispatch, SYSCALL_HAL_SOUND_OFF, headpatch_HALSoundOff, NULL, ctx);

    patchDispatchAddPatch(patchDispatch, SYSCALL_SYS_GET_ORIENTATION, NULL,
                          tailpatch_SysGetOrientation, ctx);

    patchDispatchAddPatch(patchDispatch, SYSCALL_SYS_SET_ORIENTATION, NULL,
                          tailpatch_SysSetOrientation, ctx);

    patchDispatchAddPatch(patchDispatch, SYSCALL_EVT_GET_SYS_EVENT, headpatch_EvtGetSysEvent, NULL,
                          ctx);

    patchDispatchAddPatch(patchDispatch, SYSCALL_UI_INITIALIZE, NULL, tailpatch_uiInitialize, ctx);

    return ctx;
}  //
