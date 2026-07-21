#ifndef _PATCHES_H_
#define _PATCHES_H_

#include "device_type5.h"
#include "patch_dispatch.h"
#include "syscall_dispatch.h"

#ifdef __cplusplus
extern "C" {
#endif

struct ArmCpu;
struct PatchContext;
struct SoC;
struct SystemState;

struct PatchContext* registerPatches(struct PatchDispatch* patchDispatch,
                                     struct SyscallDispatch* syscallDispatch, struct ArmCpu* cpu,
                                     struct SystemState* systemState,
                                     enum DeviceType5 deviceType, struct SoC* soc);

#ifdef __cplusplus
}
#endif

#endif  // _PATCHES_H_
