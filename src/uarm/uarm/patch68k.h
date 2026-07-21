#ifndef _PATCH_68K_H_
#define _PATCH_68K_H_

#include <stdbool.h>
#include <stdint.h>

#include "device_type5.h"

#define PATCH_68K_NVFS 1
#define PATCH_68K_ZIRE72_SOUND 2

#ifdef __cplusplus
extern "C" {
#endif

struct SoC;

void patch68kInit(uint32_t patches, struct SoC* soc);

bool patch68kHandle(uint16_t trapWord);

#ifdef __cplusplus
}
#endif

#endif  // _PATCH_68K_H_
