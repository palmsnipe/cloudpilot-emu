#ifndef _UARM_NETLIB_H_
#define _UARM_NETLIB_H_

#include <stdbool.h>
#include <stdint.h>

struct ArmCpu;

static inline bool netlibNativeCallPossible(uint32_t address) {
    return address >= 0x207f8870 && address <= 0x207f9608;
}

#ifdef __cplusplus
extern "C" {
#endif

void netlibConfigure(bool enabled, bool trace, uint16_t refNum);
void netlibReset(void);
bool netlibHandle(uint16_t trapWord);
bool netlibHandleNative(struct ArmCpu* cpu, uint32_t address);

#ifdef __cplusplus
}
#endif

#endif
