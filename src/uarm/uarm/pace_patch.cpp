#include "pace_patch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "cputil.h"

#define findCallout(var, name, location)                                                     \
    const uint32_t var =                                                                     \
        decodeBBlBlx(buffer, bufferBase, enterPace + location - 0x1fd28);                    \
    if (!var) {                                                                              \
        fprintf(stderr, "unable to locate callout for " name ", PACE will not be patched\n"); \
        return false;                                                                        \
    }                                                                                        \
    printf("found PACE callout for " name " at %#010x\n", var);

static uint32_t decodeBBlBlx(void* buffer, uint32_t bufferBase, uint32_t addr) {
    if (addr & 0x03) ERR("alignment fault in decode decodeBBlBlx: 0x%08x", addr);

    const uint32_t instruction =
        *(uint32_t*)(static_cast<uint8_t*>(buffer) + addr - bufferBase);
    const uint8_t prefix = instruction >> 24;

    int32_t offset = instruction << 8;
    offset >>= 6;
    offset += 8;

    switch (prefix) {
        case 0xea:
        case 0xeb:
            return addr + offset;

        case 0xfa:
            return addr + offset + 1;

        case 0xfb:
            return addr + offset + 3;

        default:
            return 0;
    }
}

struct PacePatch* createPacePatch() {
    struct PacePatch* patch = reinterpret_cast<PacePatch*>(malloc(sizeof(*patch)));
    memset(patch, 0, sizeof(*patch));

    return patch;
}

bool pacePatchTryInit(struct PacePatch* patch, uint32_t bufferBase, void* buffer,
                      size_t bufferSize) {
    static const uint8_t paceStartPattern[] = {
        0xF1, 0x4F, 0x2D, 0xE9, 0x00, 0x00, 0x9D, 0xE5, 0x44, 0xA0, 0x90, 0xE5, 0x48, 0x40, 0x90,
        0xE5, 0x04, 0x50, 0x80, 0xE2, 0x24, 0x60, 0x80, 0xE2, 0xB2, 0x70, 0xDA, 0xE0, 0x44, 0xB0,
        0x8F, 0xE2, 0x01, 0x00, 0x00, 0xEA, 0xC0, 0x0C, 0x14, 0xE3, 0x47, 0x17, 0x00, 0x1A, 0x07,
        0x84, 0xA0, 0xE1, 0x27, 0x84, 0x88, 0xE1, 0xF0, 0x0C, 0x08, 0xE2, 0x20, 0x05, 0x9B, 0xE7,
        0xB2, 0x70, 0xDA, 0xE0, 0x00, 0xF0, 0x8B, 0xE0, 0x00, 0x00, 0x9D, 0xE5, 0x02, 0xA0, 0x4A,
        0xE2, 0x44, 0xA0, 0x80, 0xE5, 0x48, 0x40, 0x80, 0xE5, 0x00, 0x80, 0x80, 0xE5, 0x18, 0x90,
        0x9D, 0xE5, 0x00, 0x00, 0xA0, 0xE3, 0xF2, 0x4F, 0xBD, 0xE8, 0x1E, 0xFF, 0x2F, 0xE1};

    static const uint32_t patchedStartPattern[] = {
        INSTR_PACE_ENTER,
        INSTR_PACE_RESUME,
        INSTR_PACE_RETURN_FROM_CALLOUT,
    };

    if (!buffer) return false;

    uint32_t paceLocation = UINT32_MAX;
    bool alreadyPatched = false;
    if (bufferSize < sizeof(paceStartPattern)) return false;

    for (uint32_t i = 0; i <= bufferSize - sizeof(paceStartPattern); i += 4) {
        const bool original =
            memcmp(static_cast<uint8_t*>(buffer) + i, paceStartPattern,
                   sizeof(paceStartPattern)) == 0;
        const bool patched =
            memcmp(static_cast<uint8_t*>(buffer) + i, patchedStartPattern,
                   sizeof(patchedStartPattern)) == 0 &&
            memcmp(static_cast<uint8_t*>(buffer) + i + sizeof(patchedStartPattern),
                   paceStartPattern + sizeof(patchedStartPattern),
                   sizeof(paceStartPattern) - sizeof(patchedStartPattern)) == 0;
        if (!original && !patched) continue;

        if (paceLocation != UINT32_MAX) {
            fprintf(stderr,
                    "PACE signature found in both %#010x and %#010x, PACE will not be patched\n",
                    paceLocation, i);
            return false;
        }

        paceLocation = i;
        alreadyPatched = patched;
    }

    if (paceLocation == UINT32_MAX) return false;

    const uint32_t enterPace = bufferBase + paceLocation;
    printf("found PACE entry at %#010x\n", enterPace);

    findCallout(calloutSyscall, "syscall", 0x25894);
    findCallout(calloutDivu, "divu", 0x22ab0);
    findCallout(calloutDivs, "divs", 0x22a5c);
    findCallout(calloutIllegalInstr, "illegal instruction", 0x25b10);
    findCallout(calloutLine1010, "line 1010", 0x25a18);
    findCallout(calloutLine1111, "line 1111", 0x25a54);
    findCallout(calloutTrap0, "trap 0", 0x25808);
    findCallout(calloutTrap8, "trap 8", 0x25844);
    findCallout(calloutUnimplementedInstr, "unimplemented instruction", 0x25b30);

    if (!alreadyPatched) {
        ((uint32_t*)buffer)[(paceLocation >> 2)] = INSTR_PACE_ENTER;
        ((uint32_t*)buffer)[(paceLocation >> 2) + 1] = INSTR_PACE_RESUME;
        ((uint32_t*)buffer)[(paceLocation >> 2) + 2] = INSTR_PACE_RETURN_FROM_CALLOUT;
    }

    patch->enterPace = enterPace;
    patch->resumePace = patch->enterPace + 4;
    patch->returnFromCallout = patch->enterPace + 8;
    patch->calloutSyscall = calloutSyscall;
    patch->calloutIllegalInstr = calloutIllegalInstr;
    patch->calloutDivu = calloutDivu;
    patch->calloutDivs = calloutDivs;
    patch->calloutLine1010 = calloutLine1010;
    patch->calloutLine1111 = calloutLine1111;
    patch->calloutTrap0 = calloutTrap0;
    patch->calloutTrap8 = calloutTrap8;
    patch->calloutUnimplementedInstr = calloutUnimplementedInstr;

    printf("patching PACE\n");

    return true;
}

void pacePatchInit(struct PacePatch* patch, uint32_t romBase, void* rom, size_t romSize) {
    if (!pacePatchTryInit(patch, romBase, rom, romSize))
        fprintf(stderr, "unable to locate PACE, will not be patched\n");
}

bool pacePatchRemove(struct PacePatch* patch, uint32_t bufferBase, void* buffer,
                     size_t bufferSize) {
    static const uint32_t originalStart[] = {
        0xe92d4ff1,
        0xe59d0000,
        0xe590a044,
    };
    static const uint32_t patchedStart[] = {
        INSTR_PACE_ENTER,
        INSTR_PACE_RESUME,
        INSTR_PACE_RETURN_FROM_CALLOUT,
    };

    if (!patch->enterPace || patch->enterPace < bufferBase ||
        patch->enterPace - bufferBase + sizeof(originalStart) > bufferSize)
        return false;

    uint32_t* entry =
        (uint32_t*)(static_cast<uint8_t*>(buffer) + patch->enterPace - bufferBase);
    if (memcmp(entry, patchedStart, sizeof(patchedStart)) != 0) return false;

    memcpy(entry, originalStart, sizeof(originalStart));
    patch->enterPace = 0;

    return true;
}
