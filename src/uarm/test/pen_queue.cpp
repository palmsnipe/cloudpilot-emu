#include <gtest/gtest.h>

#include "soc_generic_impl.h"

#include <utility>
#include <vector>

namespace {
    class PenQueueSoc : public SocGeneric<PenQueueSoc> {
       public:
        static constexpr auto MEMORY_SYSTEM_KIND = ARM_MEMORY_SYSTEM_MMU;

        PenQueueSoc() {
            displayConfiguration = deviceConfigurationDisplayConfigForMode(GetDisplayMode());
        }

        void Tick() { PumpEventQueues(); }
        void OnTouch(int x, int y) { points.emplace_back(x, y); }
        void OnEngageKey(KeyId, bool) {}
        void OnReset() {}
        void OnLoad(SavestateLoader<ChunkType>&) {}
        template <typename T>
        void OnSave(T&) {}
        uint32_t DispatchTicks(uint32_t, uint32_t) { return 0; }

        uint32_t* GetPendingFrame(uint32_t&, uint32_t&) override { return nullptr; }
        uint32_t* GetCurrentFrame() override { return nullptr; }
        void ResetPendingFrame() override {}
        DeviceType5 GetDeviceType() override { return deviceTypeTX; }
        DisplayMode GetDisplayMode() override { return DisplayMode::mode_320x480; }
        void SuspendTimerInterrupts(bool) override {}
        bool LcdEnabled() override { return true; }

        std::vector<std::pair<int, int>> points;

       protected:
        void OnSetFramebufferDirty() override {}
        bool OnSleep() override { return false; }
        void OnWakeup() override {}
        void OnSetAudioQueue(AudioQueue*) override {}
        void OnSetPcmOutputEnabled() override {}
        void OnSetPcmSuspended() override {}
        void OnSdInsert() override {}
        void OnSdRemount() override {}
        void OnSdEject() override {}
    };

    TEST(PenQueue, QuickDragPreservesFirstAndLastContact) {
        PenQueueSoc soc;
        soc.PenDown(70, 240);
        soc.PenDown(100, 220);
        soc.PenDown(220, 160);
        soc.PenUp();

        soc.Tick();
        soc.Tick();
        EXPECT_EQ(soc.points, (std::vector<std::pair<int, int>>{{70, 240}}));
        for (int i = 0; i < 10; ++i) soc.Tick();
        EXPECT_EQ(soc.points,
                  (std::vector<std::pair<int, int>>{{70, 240}, {220, 160}, {-1, -1}}));
    }

    TEST(PenQueue, QuickTapStillReleases) {
        PenQueueSoc soc;
        soc.PenDown(10, 20);
        soc.PenUp();
        for (int i = 0; i < 4; ++i) soc.Tick();
        EXPECT_EQ(soc.points, (std::vector<std::pair<int, int>>{{10, 20}, {-1, -1}}));
    }
}  // namespace
