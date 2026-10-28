#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "CPU.h"
#include "mem.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "pxa_PWM.h"
#include "pxa_PwrClk.h"
#include "pxa_identity.h"
#include "savestate/savestateAll.h"
#include "system_state.h"

namespace {
    constexpr uint32_t kPower = 0x40f00000;
    constexpr std::array<uint32_t, 4> kPwm = {PXA_PWM0_BASE, PXA_PWM1_BASE,
                                               PXA_PWM2_BASE, PXA_PWM3_BASE};

    class Pxa270StateTest : public ::testing::Test {
       protected:
        ArmMem* mem = memInit();
        ArmCpu* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                              pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2),
                              initPatchDispatch(), createPacePatch(), createSystemState());
        PxaPwrClk* power = pxaPwrClkInit(cpu, mem, nullptr, true);
        std::array<PxaPwm*, 4> pwm{};

        void SetUp() override {
            for (unsigned i = 0; i < pwm.size(); ++i) pwm[i] = pxaPwmInit(mem, kPwm[i]);
        }
        void Write(uint32_t address, uint32_t value) {
            ASSERT_TRUE(memAccess(mem, address, 4, true, &value));
        }
        uint32_t Read(uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(memAccess(mem, address, 4, false, &value));
            return value;
        }
    };

    struct PeripheralState {
        PxaPwrClk* power;
        std::array<PxaPwm*, 4> pwm;
        template <typename T> void Save(T& state) {
            pxaPwrClkSave(power, state);
            for (unsigned i = 0; i < pwm.size(); ++i) pxaPwmSave(pwm[i], state, i);
        }
        void Load(SavestateLoader<ChunkType>& state) {
            pxaPwrClkLoad(power, state);
            for (unsigned i = 0; i < pwm.size(); ++i) pxaPwmLoad(pwm[i], state, i);
        }
    };

    // Build a real version-zero chunk using the original PXA255-compatible layout.
    struct OldPowerState {
        template <typename T> void Save(T& state) {
            auto* chunk = state.GetChunk(ChunkType::pxaPwrClk, 0);
            SaveChunkHelper helper(*chunk);
            uint32_t value = 0x123, gpio[4] = {};
            bool turbo = false;
            for (unsigned i = 0; i < 11; ++i) helper.Do32(value);
            helper.DoBuffer32(gpio, 4).Do32(value).Do32(value).DoBool(turbo);
        }
    };
    struct PowerOnly {
        PxaPwrClk* power;
        void Load(SavestateLoader<ChunkType>& state) { pxaPwrClkLoad(power, state); }
    };

    TEST_F(Pxa270StateTest, FourPwmChannelsAndPowerRegistersRoundTripIndependently) {
        for (unsigned i = 0; i < pwm.size(); ++i) {
            Write(kPwm[i], 0x11 + i);
            Write(kPwm[i] + 4, 0x31 + i);
            Write(kPwm[i] + 8, 0x51 + i);
        }
        Write(kPower + 0x38, 0x100);
        Write(kPower + 0x40, 0x00100410);
        Write(kPower + 0x4c, 0x2d);
        Write(kPower + 0x50, 0x12345);
        Write(kPower + 0x80, 0x1234);
        Write(kPower + 0xfc, 0x1357);
        PeripheralState harness{power, pwm};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(harness));
        for (unsigned i = 0; i < pwm.size(); ++i) Write(kPwm[i], 0);
        Write(kPower + 0x38, 0);
        Write(kPower + 0x50, 0);
        Write(kPower + 0xfc, 0);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), harness));
        for (unsigned i = 0; i < pwm.size(); ++i) {
            EXPECT_EQ(Read(kPwm[i]), 0x11 + i);
            EXPECT_EQ(Read(kPwm[i] + 4), 0x31 + i);
            EXPECT_EQ(Read(kPwm[i] + 8), 0x51 + i);
        }
        EXPECT_EQ(Read(kPower + 0x38), 0x100u);
        EXPECT_EQ(Read(kPower + 0x40), 0x00100410u);
        EXPECT_EQ(Read(kPower + 0x4c), 0x2du);
        EXPECT_EQ(Read(kPower + 0x50), 0x12345u);
        EXPECT_EQ(Read(kPower + 0x80), 0x1234u);
        EXPECT_EQ(Read(kPower + 0xfc), 0x1357u);
        Write(kPower + 0x54, 0x12345);  // clear status without touching enable
        EXPECT_EQ(Read(kPower + 0x50), 0x12345u);
    }

    TEST_F(Pxa270StateTest, VersionZeroPowerSnapshotClearsUnstoredRegisters) {
        Write(kPower + 0x38, 0x100);
        Write(kPower + 0x50, 0x12345);
        Write(kPower + 0x80, 0x1234);
        OldPowerState old;
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(old));
        PowerOnly target{power};
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(kPower + 0x38), 0u);
        EXPECT_EQ(Read(kPower + 0x50), 0u);
        EXPECT_EQ(Read(kPower + 0x80), 0u);
        EXPECT_EQ(Read(0x41300000), 0x123u);
    }
}  // namespace
