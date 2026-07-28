#include <PalmOS.h>
#include <PceNativeCall.h>

#include "resource.h"

#define ARMLET_TYPE 'armc'
#define ARMLET_ID 1

static Boolean HasNativeArmRuntime(void)
{
    UInt32 romVersion = 0;

    if (FtrGet(sysFtrCreator, sysFtrNumROMVersion, &romVersion) != errNone)
        return false;

    return romVersion >= sysMakeROMVersion(5, 0, 0, sysROMStageRelease, 0);
}

static UInt32 RunBlxLrTest(void)
{
    MemHandle armletHandle;
    NativeFuncType *armletEntryP;
    UInt32 result;

    armletHandle = DmGetResource(ARMLET_TYPE, ARMLET_ID);
    if (armletHandle == NULL) return 0xffffffffUL;

    armletEntryP = (NativeFuncType *)MemHandleLock(armletHandle);
    if (armletEntryP == NULL) {
        DmReleaseResource(armletHandle);
        return 0xffffffffUL;
    }

    result = PceNativeCall(armletEntryP, NULL);
    MemHandleUnlock(armletHandle);
    DmReleaseResource(armletHandle);
    return result;
}

UInt32 PilotMain(UInt16 command, void *commandPBP, UInt16 launchFlags)
{
    UInt32 result;

    (void)commandPBP;
    (void)launchFlags;

    if (command != sysAppLaunchCmdNormalLaunch) return errNone;

    if (!HasNativeArmRuntime()) {
        FrmAlert(UnsupportedAlert);
        return errNone;
    }

    result = RunBlxLrTest();
    if (result == 1)
        FrmAlert(PassAlert);
    else if (result == 0)
        FrmAlert(FailAlert);
    else
        FrmAlert(ErrorAlert);

    return errNone;
}
