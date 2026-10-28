#ifndef _PXA_IDENTITY_H_
#define _PXA_IDENTITY_H_

#include <cstdint>

// CP15 processor and cache IDs for the emulated PXA revisions. PXA270 is C0;
// its JTAG ID is a different value and must not be returned by CP15.
constexpr uint32_t pxaCpuIdForSocRev(uint_fast8_t socRev) {
    return socRev == 2 ? 0x69054114u : 0x69052d06u;
}

constexpr uint32_t pxaCacheIdForSocRev(uint_fast8_t socRev) {
    return socRev == 2 ? 0x0b1aa1aau : 0x0b16a16au;
}

#endif
