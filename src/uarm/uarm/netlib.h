#ifndef _UARM_NETLIB_H_
#define _UARM_NETLIB_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void netlibConfigure(bool enabled, bool trace, uint16_t refNum);
void netlibReset(void);
bool netlibHandle(uint16_t trapWord);

#ifdef __cplusplus
}
#endif

#endif
