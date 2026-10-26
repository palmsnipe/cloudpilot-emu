#ifndef _UARM_NETLIB_H_
#define _UARM_NETLIB_H_

#include <stdbool.h>
#include <stdint.h>

struct ArmCpu;

#ifdef __cplusplus
extern "C" {
#endif

extern uint32_t netlibNativeMinAddress;
extern uint32_t netlibNativeMaxAddress;

static inline bool netlibNativeCallPossible(uint32_t address) {
    return address >= netlibNativeMinAddress && address <= netlibNativeMaxAddress;
}

bool netlibConfigure(bool enabled, bool trace, uint16_t refNum, struct ArmCpu* cpu,
                     uint32_t nativeCodeBase);
void netlibReset(void);
bool netlibHandle(uint16_t trapWord);
bool netlibHandleNative(struct ArmCpu* cpu, uint32_t address);
uint16_t netlibGetRefNum(void);

#ifdef __cplusplus
}
#endif

#endif
