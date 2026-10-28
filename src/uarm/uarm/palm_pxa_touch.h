#ifndef _PALM_PXA_TOUCH_H_
#define _PALM_PXA_TOUCH_H_

#include "device_type5.h"

// The ROM's WM9712 driver complements the 12-bit ADC readings before
// passing them to the Palm OS pen-coordinate conversion routines.
constexpr int palmPxaTouchYScale(DeviceType5 type) { return type == deviceTypeTX ? 7 : 8; }
constexpr int palmPxaTouchAdcX(int x) { return 320 + 9 * x; }
constexpr int palmPxaTouchAdcY(DeviceType5 type, int y) {
    return 3800 - palmPxaTouchYScale(type) * y;
}
constexpr int palmPxaTouchRawToScreenY(DeviceType5 type, int y) {
    return (y - 295) / palmPxaTouchYScale(type);
}
constexpr int palmPxaTouchScreenToRawY(DeviceType5 type, int y) {
    return 295 + y * palmPxaTouchYScale(type);
}

#endif
