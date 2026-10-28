#include "palm_pxa_touch.h"

#include <gtest/gtest.h>

#include "ac97dev_WM9712L.h"
#include "mem.h"
#include "pxa_AC97.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "session/session_file5.h"

#include <vector>

namespace {
    TEST(PalmPxaTouch, AdcCoordinatesCoverBothDevicesAndRoundTrip) {
        for (const auto type : {deviceTypeZire72, deviceTypeTX}) {
            const int height = type == deviceTypeTX ? 480 : 440;
            for (int x = 0; x < 320; ++x) {
                const int adc = palmPxaTouchAdcX(x);
                ASSERT_GE(adc, 0);
                ASSERT_LE(adc, 4095);
                EXPECT_EQ((3775 - (4095 - adc)) / 9, x);
            }
            for (int y = 0; y < height; ++y) {
                const int adc = palmPxaTouchAdcY(type, y);
                ASSERT_GE(adc, 0);
                ASSERT_LE(adc, 4095);
                const int raw = 4095 - adc;
                EXPECT_EQ(palmPxaTouchRawToScreenY(type, raw), y);
                EXPECT_EQ(palmPxaTouchScreenToRawY(type, y), raw);
            }
        }
    }

    TEST(PalmPxaTouch, CodecWaitPreservesUnreadCoordinate) {
        // The interrupt controller remains masked, so this fixture needs no CPU.
        auto* mem = memInit();
        auto* ic = pxaIcInit(nullptr, mem, nullptr, 1);
        auto* dma = pxaDmaInit(mem, {}, ic);
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        auto* codec = wm9712LInit(ac97, nullptr, -1);
        const auto writeReg = [mem](uint32_t reg, uint32_t value) {
            ASSERT_TRUE(memAccess(mem, 0x40500200 + 2 * reg, 4, true, &value));
        };
        const auto readResult = [mem]() {
            uint32_t value = 0;
            EXPECT_TRUE(memAccess(mem, 0x405002f4, 4, false, &value));
            return value;
        };

        wm9712LsetPen(codec, 1000, 2000, 100);
        writeReg(0x78, 0xc200);  // digitizer enabled, WAIT enabled
        writeReg(0x76, 0x8800);  // poll X/Y coordinate pair
        wm9712Lperiodic(codec);
        wm9712LsetPen(codec, 1100, 2100, 100);  // moving must not discard the pair
        wm9712Lperiodic(codec);
        uint32_t control = 0;
        EXPECT_TRUE(memAccess(mem, 0x405002ec, 4, false, &control));
        EXPECT_TRUE(memAccess(mem, 0x405002ec, 4, false, &control));
        EXPECT_NE(control & 0x8000u, 0u);
        EXPECT_EQ(readResult(), 0x93e8u);  // X was not overwritten by Y
        wm9712Lperiodic(codec);
        EXPECT_EQ(readResult(), 0xa7d0u);
        EXPECT_TRUE(memAccess(mem, 0x405002ec, 4, false, &control));
        EXPECT_TRUE(memAccess(mem, 0x405002ec, 4, false, &control));
        EXPECT_EQ(control & 0x8000u, 0u);
    }

    TEST(PalmPxaTouch, PollWithPenDetectionWaitsForContact) {
        auto* mem = memInit();
        auto* ic = pxaIcInit(nullptr, mem, nullptr, 1);
        auto* dma = pxaDmaInit(mem, {}, ic);
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        auto* codec = wm9712LInit(ac97, nullptr, -1);
        const auto writeReg = [mem](uint32_t reg, uint32_t value) {
            ASSERT_TRUE(memAccess(mem, 0x40500200 + 2 * reg, 4, true, &value));
        };
        const auto readReg = [mem](uint32_t reg) {
            uint32_t value = 0;
            EXPECT_TRUE(memAccess(mem, 0x40500200 + 2 * reg, 4, false, &value));
            EXPECT_TRUE(memAccess(mem, 0x40500200 + 2 * reg, 4, false, &value));
            return value;
        };
        writeReg(0x78, 0xc800);  // powered, measure only when pen is down
        writeReg(0x76, 0x9000);  // poll X
        wm9712Lperiodic(codec);
        EXPECT_NE(readReg(0x76) & 0x8000u, 0u);
        EXPECT_EQ(readReg(0x7a), 0u);
        wm9712LsetPen(codec, 1000, 2000, 100);
        wm9712Lperiodic(codec);
        EXPECT_EQ(readReg(0x76) & 0x8000u, 0u);
        EXPECT_EQ(readReg(0x7a), 0x93e8u);
    }

    TEST(PalmPxaTouch, WaitKeepsUnreadDataAcrossPenRelease) {
        auto* mem = memInit();
        auto* ic = pxaIcInit(nullptr, mem, nullptr, 1);
        auto* dma = pxaDmaInit(mem, {}, ic);
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        auto* codec = wm9712LInit(ac97, nullptr, -1);
        const auto writeReg = [mem](uint32_t reg, uint32_t value) {
            ASSERT_TRUE(memAccess(mem, 0x40500200 + 2 * reg, 4, true, &value));
        };
        wm9712LsetPen(codec, 1000, 2000, 100);
        writeReg(0x78, 0xc200);  // WAIT
        writeReg(0x76, 0x8800);  // poll X/Y
        wm9712Lperiodic(codec);
        wm9712LsetPen(codec, -1, -1, -1);
        wm9712Lperiodic(codec);
        uint32_t result = 0;
        ASSERT_TRUE(memAccess(mem, 0x405002f4, 4, false, &result));
        EXPECT_EQ(result, 0x13e8u);  // old X remains, but PNDN reflects pen-up
    }

    TEST(PalmPxaTouch, OlderSessionsUseTheDeviceDisplaySize) {
        const uint8_t metadata = 42;
        for (const auto type : {deviceTypeE2, deviceTypeFrankenE2, deviceTypeZire72,
                                deviceTypeTX, deviceTypePV}) {
            SessionFile5 session;
            session.SetDeviceType(type).SetDisplayMode(5).SetMetadata(1, &metadata);
            ASSERT_TRUE(session.Serialize());
            const auto* data = static_cast<const uint8_t*>(session.GetSerializedSession());
            std::vector<uint8_t> legacy(data, data + session.GetSerializedSessionSize());
            legacy[4] = 3;  // V3 did not store a display mode.
            legacy.erase(legacy.begin() + 12, legacy.begin() + 16);
            SessionFile5 restored;
            ASSERT_TRUE(restored.Deserialize(legacy.size(), legacy.data()));
            EXPECT_EQ(restored.GetDisplayMode(),
                      type == deviceTypeE2 || type == deviceTypeZire72 ? 5 : 6);
        }
    }
}  // namespace
