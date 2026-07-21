#include "patch68k.h"

#include "SoC.h"
#include "netlib.h"
#include "pace.h"
#include "syscall_68k.h"

static bool patchNVFS = false;
static bool patchZire72Sound = false;
static struct SoC* patchSoc = NULL;

void patch68kInit(uint32_t patches, struct SoC* soc) {
    patchNVFS = (patches & PATCH_68K_NVFS) != 0;
    patchZire72Sound = (patches & PATCH_68K_ZIRE72_SOUND) != 0;
    patchSoc = soc;
}

bool patch68kHandle(uint16_t trapWord) {
    if (netlibHandle(trapWord)) return true;
    if (patchZire72Sound && trapWord == SYSCALL_68K_SND_PLAY_SYSTEM_SOUND) {
        const uint16_t soundId = paceGet16(paceGetAreg(7));
        socPlaySystemSound(patchSoc, soundId);
        paceSetDreg(0, 0);
        return true;
    }
    // ATM this is a hack, but it currently is more efficient than a bitfield or pointer array,
    // and chances are that that's all we'll ever need.
    if (!patchNVFS) return false;
    if (trapWord < SYSCALL_68K_DM_SYNC || trapWord > SYSCALL_68K_DM_SYNC_DATABASE) return false;

    paceSetDreg(0, 0);
    return true;
}
