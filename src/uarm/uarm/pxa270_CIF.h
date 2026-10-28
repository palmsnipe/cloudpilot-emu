#ifndef _PXA270_CIF_H_
#define _PXA270_CIF_H_

#include <cstddef>
#include "mem.h"
#include "reschedule.h"


struct PxaCif;
struct PxaDma;
struct PxaIc;
struct PxaI2c;

struct PxaCif* pxaCifInit(struct ArmMem* physMem, struct PxaDma* dma, struct PxaIc* ic,
                          struct PxaI2c* i2c, bool attachSensor,
                          struct Reschedule reschedule = {nullptr, nullptr});
void pxaCifReset(struct PxaCif* cif);
void pxaCifPeriodic(struct PxaCif* cif);
bool pxaCifTaskRequired(const struct PxaCif* cif);
bool pxaCifSetRgbImage(struct PxaCif* cif, const uint8_t* pixels, uint32_t width,
                       uint32_t height, uint32_t pitch);

size_t pxaCifSavestateFrameBytes(const struct PxaCif* cif);
template <typename T> void pxaCifSave(struct PxaCif* cif, T& state);
template <typename T> void pxaCifLoad(struct PxaCif* cif, T& loader);

#endif
