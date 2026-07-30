#ifndef _PXA270_CIF_H_
#define _PXA270_CIF_H_

#include "mem.h"

#ifdef __cplusplus
extern "C" {
#endif

struct PxaCif;
struct SocDma;
struct SocIc;
struct SocI2c;

struct PxaCif* pxaCifInit(struct ArmMem* physMem, struct SocDma* dma, struct SocIc* ic,
                          struct SocI2c* i2c, bool attachSensor);
void pxaCifReset(struct PxaCif* cif);
void pxaCifPeriodic(struct PxaCif* cif);
bool pxaCifSetRgbImage(struct PxaCif* cif, const uint8_t* pixels, uint32_t width,
                       uint32_t height, uint32_t pitch);

#ifdef __cplusplus
}
#endif

#endif
