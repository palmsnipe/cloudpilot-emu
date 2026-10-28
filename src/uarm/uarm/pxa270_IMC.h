//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _PXA270_IMC_H_
#define _PXA270_IMC_H_

#include "mem.h"

struct PxaImc;

struct PxaImc* pxaImcInit(struct ArmMem* physMem);

template <typename T> void pxaImcSave(struct PxaImc* imc, T& state);
template <typename T> void pxaImcLoad(struct PxaImc* imc, T& loader);

#endif
