#ifndef _UARM_NETLIB_NATIVE_H_
#define _UARM_NETLIB_NATIVE_H_

#include <stdbool.h>
#include <stdint.h>

struct ArmCpu;

bool netlibNativeConfigure(bool enabled, bool trace, struct ArmCpu* cpu, uint32_t codeBase);
void netlibNativeReset(void);
bool netlibNativeHandle(struct ArmCpu* cpu, uint32_t address);
uint32_t netlibNativeEntryForTrap(uint16_t trap);

#endif
