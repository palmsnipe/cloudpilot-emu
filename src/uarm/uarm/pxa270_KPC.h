//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _PXA270_KPC_H_
#define _PXA270_KPC_H_

#include <cstdint>

#include "mem.h"
#include "pxa_IC.h"

struct PxaKpc;
struct PxaGpio;

struct PxaKpc *pxaKpcInit(struct ArmMem *physMem, struct PxaIc *ic);
void pxaKpcSetGpio(struct PxaKpc *kpc, struct PxaGpio *gpio);
bool pxaKpcRestoreLegacyPalmMatrix(struct PxaKpc *kpc);
void pxaKpcRefreshMatrixPins(struct PxaKpc *kpc);
bool pxaKpcOutputLevel(const struct PxaKpc* kpc, unsigned column);

// keep in mind that colums are out and rows are in
void pxaKpcMatrixKeyChange(struct PxaKpc *kpc, uint_fast8_t row, uint_fast8_t col, bool isDown);
void pxaKpcDirectKeyChange(struct PxaKpc *kpc, uint_fast8_t keyIdx, bool isDown);
void pxaKpcJogInput(struct PxaKpc *kpc, uint_fast8_t jogIdx, bool up);  // else down

template <typename T> void pxaKpcSave(struct PxaKpc *kpc, T &state);
template <typename T> void pxaKpcLoad(struct PxaKpc *kpc, T &loader);

#endif
