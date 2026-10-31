#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "CPU.h"
#include "soc_generic_impl.h"
#include "soc_PXA.h"
#include "pxa_GPIO.h"
#include "pxa_PwrClk.h"
#include "pxa_identity.h"
#include "system_state.h"
#include "audio_queue.h"

namespace {
    class Pxa270InputTest : public testing::Test {
       protected:
        std::vector<uint32_t> rom = std::vector<uint32_t>(1024, 0xeafffffe);
        std::unique_ptr<SocPXA> soc;
        void Init(DeviceType5 device = deviceTypeZire72) {
            // A visible instruction counter distinguishes a held CPU from boot.
            rom[0] = 0xe2844001; // ADD r4,r4,#1
            rom[1] = 0xeafffffd; // B 0
            rom[0x100 / 4] = 0xee070e10;
            soc = std::make_unique<SocPXA>(device, 16u << 20, rom.data(), rom.size() * 4,
                                          nullptr, 0, -1, 2);
        }
        void Write(uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(soc->GetCpu(), &value, address, 4, true));
        }
        uint32_t Read(uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(soc->GetCpu(), &value, address, 4, false));
            return value;
        }
        void Advance(uint64_t ns) { soc->Run(ns, 1000000000); }
        void Sleep(uint32_t mode) {
            cpuSetReg(soc->GetCpu(), 0, mode);
            cpuSetReg(soc->GetCpu(), 15, 0x100);
            cpuCyclePure(soc->GetCpu());
            ASSERT_TRUE(soc->IsSleeping());
        }
        std::vector<uint8_t> Snapshot() {
            EXPECT_TRUE(soc->Save());
            auto state = soc->GetSavestate();
            auto data = static_cast<const uint8_t*>(state.data);
            return {data, data + state.size};
        }
    };

    TEST_F(Pxa270InputTest, GpioResetQualifiesLevelOverridesDirectionAndRetainsItsOwnDomains) {
        for (auto device : {deviceTypeZire72, deviceTypeTX}) for (bool idle : {false, true}) {
            Init(device);
            Write(0x40f00030, 15);
            Write(0x41300000, 0x321);
            Write(0x41300004, 0x12345);
            Write(0x40900000, 0x12345678); // RTC RCNR
            Write(0x4090000c, 0x1234); // RTC trim
            Write(0x48000000, 0x12345678); // memory controller MDCNFG
            const auto memory = Read(0x48000000);
            Write(0x40e0000c, 2); // GPIO1 output (reset overrides direction)
            Write(0x40e00018, 2); // high latch
            Write(0x40f0001c, 0x1010); // GPR_EN and GP_ROD
            Write(0x40a00010, 1234); // timer must reset
            Advance(1000); // undriven GPIO1 must default inactive
            EXPECT_EQ(Read(0x40f00030), 0u);
            if (idle) Sleep(1);
            soc->SetGpioResetInput(true);
            Advance(307);
            EXPECT_EQ(Read(0x40f00030), 0u);
            Advance(1);
            EXPECT_EQ(Read(0x40f00030), 8u);
            EXPECT_EQ(Read(0x41300000), 0x321u);
            EXPECT_EQ(Read(0x41300004), 0x12345u);
            EXPECT_EQ(Read(0x40900000), 0x12345678u);
            EXPECT_EQ(Read(0x4090000c), 0x1234u);
            EXPECT_EQ(Read(0x48000000), memory);
            EXPECT_EQ(Read(0x40f0001c), 0x1010u);
            EXPECT_EQ(Read(0x40a00010), 0u);
            EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 15), 0u);
            Advance(1000); // still held, including timer
            EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 15), 0u);
            EXPECT_EQ(Read(0x40a00010), 0u);
            soc->SetGpioResetInput(false);
            Advance(20);
            EXPECT_GT(cpuGetRegExternal(soc->GetCpu(), 4), 0u);
            Write(0x40f00030, 8);
            soc->SetGpioResetInput(true);
            Advance(1000); // disarmed until PCFR explicitly written again
            EXPECT_EQ(Read(0x40f00030), 0u);
            Write(0x40f0001c, 0x10);
            Advance(308);
            EXPECT_EQ(Read(0x40f00030), 8u);
        }
    }

    TEST_F(Pxa270InputTest, ShortPulseFrequencyChangeAndSnapshotPreserveQualification) {
        Init();
        soc->SetGpioResetInput(true); // pre-enable low must be sampled
        Write(0x40f00030, 15);
        Write(0x40f0001c, 0x10);
        Advance(200);
        auto state = Snapshot();
        soc->SetGpioResetInput(false);
        Advance(1000);
        EXPECT_EQ(Read(0x40f00030), 0u);
        ASSERT_TRUE(soc->Load(state.size(), state.data()));
        Advance(107);
        EXPECT_EQ(Read(0x40f00030), 0u);
        Advance(1);
        EXPECT_EQ(Read(0x40f00030), 8u);
        soc->SetGpioResetInput(false);
        Advance(230);
        Write(0x40f00030, 15);
        soc->SetFrequencyChangeActive(true);
        Write(0x40f0001c, 0x10);
        soc->SetGpioResetInput(true);
        Advance(10000);
        EXPECT_EQ(Read(0x40f00030), 0u);
        soc->SetFrequencyChangeActive(false);
        Advance(307);
        EXPECT_EQ(Read(0x40f00030), 0u);
        Advance(1);
        EXPECT_EQ(Read(0x40f00030), 8u);
    }

    TEST_F(Pxa270InputTest, LowPowerGpioResetWaitsForWakeAndStableSupplies) {
        for (unsigned mode : {2u, 3u, 7u}) {
            Init();
            Write(0x40f00030, 15);
            Write(0x40f0001c, 0x10);
            soc->SetPowerSuppliesStable(false);
            Sleep(mode);
            soc->SetGpioResetInput(true);
            Advance(99999);
            EXPECT_TRUE(soc->IsSleeping());
            if (mode == 7) soc->SetPowerSuppliesStable(true);
            Advance(1);
            EXPECT_FALSE(soc->IsSleeping());
            if (mode == 7) soc->SetPowerSuppliesStable(false);
            Advance(2000000);
            EXPECT_EQ(Read(0x40f00030) & 8, 0u);
            soc->SetPowerSuppliesStable(true);
            auto state = Snapshot();
            Advance(1000000);
            EXPECT_EQ(Read(0x40f00030) & 8, 0u);
            Advance(1);
            EXPECT_EQ(Read(0x40f00030) & 12, mode == 2 ? 8u : 12u);
            Advance(1000); // stuck-low low-power source is disabled, boot resumes
            EXPECT_EQ(Read(0x40f0001c) & 0x10, 0u);
            EXPECT_GT(cpuGetRegExternal(soc->GetCpu(), 4), 0u);
            ASSERT_TRUE(soc->Load(state.size(), state.data()));
            Advance(1000001);
            EXPECT_EQ(Read(0x40f00030) & 8, 8u);
        }
    }

    TEST_F(Pxa270InputTest, ResetReleaseKeepsMinimumHoldAndHostResetPreservesPhysicalFaults) {
        Init();
        Write(0x40f00030, 15);
        Write(0x40f0001c, 0x10);
        soc->SetGpioResetInput(true);
        Advance(308);
        soc->SetGpioResetInput(false);
        auto held = Snapshot();
        Advance(229);
        EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 15), 0u);
        Advance(10);
        EXPECT_GT(cpuGetRegExternal(soc->GetCpu(), 4), 0u);
        ASSERT_TRUE(soc->Load(held.size(), held.data()));
        Advance(229);
        EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 15), 0u);
        Advance(10);
        EXPECT_GT(cpuGetRegExternal(soc->GetCpu(), 4), 0u);
        soc->SetPowerFaultInputs(true, false);
        Advance(1);
        ASSERT_TRUE(soc->IsSleeping());
        soc->Reset();
        Advance(1);
        EXPECT_TRUE(soc->IsSleeping()); // host reset cannot release an external fault
        EXPECT_EQ(Read(0x40f00004) & 2, 2u);
    }

    TEST_F(Pxa270InputTest, LowPowerShortResetPulseWakesWithoutGpioReset) {
        for (unsigned mode : {2u, 3u, 7u}) {
            Init();
            Write(0x40f00030, 15);
            Write(0x40f0001c, 0x10);
            Sleep(mode);
            soc->SetGpioResetInput(true);
            Advance(100000);
            ASSERT_FALSE(soc->IsSleeping());
            soc->SetGpioResetInput(false);
            Advance(2000000);
            EXPECT_EQ(Read(0x40f00030), mode == 2 ? 0u : 4u);
        }
    }

    TEST_F(Pxa270InputTest, FaultInterruptStatusIsW1cAndSharesPowerI2cLineAcrossRestore) {
        Init();
        Write(0x40f00000, 0x15); // both IDAE, IAS
        soc->SetPowerFaultInputs(true, true);
        Advance(1);
        EXPECT_EQ(Read(0x40f00000), 0x3fu);
        EXPECT_EQ(Read(0x40d00010) & ((1u << 6) | (1u << 12)), 1u << 6);
        auto state = Snapshot();
        // Create a power-I2C transmit-empty cause on the same interrupt line.
        Write(0x40f00188, 0x50);
        Write(0x40f00190, 0x149); // unit enable, ITEIE, transfer/start
        Write(0x40f00000, 0x3f); // acknowledge fault status only
        EXPECT_EQ(Read(0x40f00000), 0x15u);
        EXPECT_NE(Read(0x40d00010) & (1u << 6), 0u);
        Write(0x40f00198, 0x6f0);
        EXPECT_EQ(Read(0x40d00010) & (1u << 6), 0u);
        ASSERT_TRUE(soc->Load(state.size(), state.data()));
        Write(0x40f00198, 0x6f0); // I2C acknowledgement cannot clear fault IRQ
        EXPECT_NE(Read(0x40d00010) & (1u << 6), 0u);
        Write(0x40f00000, 0x35); // clear INTRS, leave BIDAS/VIDAS
        EXPECT_EQ(Read(0x40f00000), 0x1fu);
        EXPECT_EQ(Read(0x40d00010) & (1u << 6), 0u);
        Advance(1000);
        EXPECT_EQ(Read(0x40f00000), 0x1fu); // held level must not retrigger acknowledged event
    }

    TEST_F(Pxa270InputTest, FaultAbortUsesXscaleExtendedFsrAndNextInstructionLink) {
        Init();
        Write(0x40f00000, 5);
        // Hold PC at a recognizable ARM boundary, then fault before executing it.
        cpuSetReg(soc->GetCpu(), 15, 0x200);
        soc->SetPowerFaultInputs(false, true);
        Advance(1);
        EXPECT_EQ(Read(0x40f00000), 0xdu);
        EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 14), 0x204u);
        EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 16) & 0x3f, 0x17u);
        // Read CP15 FSR via MRC, not a host-side implementation accessor.
        uint32_t mrc = 0xee150f10; // MRC p15,0,r0,c5,c0,0
        Write(0xa0001000, mrc);
        cpuSetReg(soc->GetCpu(), 15, 0xa0001000);
        cpuCyclePure(soc->GetCpu());
        EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 0), 0x406u);
        EXPECT_EQ(Read(0x40d00010) & (1u << 6), 0u);
    }

    TEST_F(Pxa270InputTest, AsyncFaultPreservesFiqMaskAndThumbSpsr) {
        for (bool thumb : {false, true}) for (bool fiqMasked : {false, true}) {
            Init();
            const uint32_t savedCpsr = 0xa0000093u | (thumb ? 0x20 : 0) |
                                       (fiqMasked ? 0x40 : 0);
            cpuSetReg(soc->GetCpu(), 15, 0x200);
            cpuSetReg(soc->GetCpu(), 16, savedCpsr);
            Write(0x40f00000, 5);
            soc->SetPowerFaultInputs(true, false);
            Advance(1);
            EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 14), 0x204u);
            EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 17), savedCpsr);
            EXPECT_EQ(cpuGetRegExternal(soc->GetCpu(), 16),
                      0xa0000097u | (fiqMasked ? 0x40 : 0));
        }
    }

    TEST_F(Pxa270InputTest, FaultForcesDeepSleepDropsRetentionAndLimitsWakeToGpio01) {
        for (auto device : {deviceTypeZire72, deviceTypeTX}) {
            for (bool battery : {true, false}) {
                Init(device);
                Write(0x40f00034, 0xcc000f08); // keep SRAM and active PI (overridden)
                Write(0x40f0001c, 0x40); // power I2C retention (overridden)
                Write(0x40f00050, 0xfffff);
                Write(0x40f0000c, 0x8000000b);
                Write(0x5c000000, 0xabcdef01);
                Write(0x40a00010, 0x1234);
                soc->SetPowerFaultInputs(battery, !battery);
                Advance(1000);
                EXPECT_TRUE(soc->IsSleeping());
                EXPECT_EQ(Read(0x40f00000), 0u);
                EXPECT_EQ(Read(0x40f00004) & 6, battery ? 2u : 4u);
                EXPECT_EQ(Read(0x40f0000c), 3u);
                EXPECT_EQ(Read(0x40f00050), 0u);
                EXPECT_EQ(Read(0x5c000000), 0u);
                auto state = Snapshot();
                soc->SetGpioResetInput(true); // GPIO1 edge, faults still asserted
                Advance(1000);
                EXPECT_TRUE(soc->IsSleeping());
                ASSERT_TRUE(soc->Load(state.size(), state.data()));
                soc->SetPowerFaultInputs(false, false);
                Write(0x40f0000c, 0x8000000b); // GPIO3/RTC cannot bypass fault policy
                soc->SetGpioResetInput(true);
                Advance(1);
                EXPECT_FALSE(soc->IsSleeping());
                EXPECT_EQ(Read(0x40a00010), 0u); // forced PI domain loss
            }
        }
    }

    TEST_F(Pxa270InputTest, FaultEntryClearsPreviouslyLatchedGpioAndRtcWakeStatus) {
        Init();
        Write(0x40f00004, 0x20); // enable GPIO receivers
        Write(0x40e00030, 2); // rising edge detection on GPIO1
        soc->SetGpioResetInput(true);
        soc->SetGpioResetInput(false);
        EXPECT_NE(Read(0x40e00048) & 2, 0u);
        Write(0x40900038, 1); // 1-ms periodic interval
        Write(0x40900008, 0xc000); // periodic clock and interrupt enabled
        Advance(1000000);
        ASSERT_NE(Read(0x40900008) & 0x2000, 0u);
        soc->SetPowerFaultInputs(true, false);
        Advance(1);
        EXPECT_TRUE(soc->IsSleeping());
        EXPECT_EQ(Read(0x40e00048), 0u);
        EXPECT_EQ(Read(0x40900008) & 0xe000, 0xc000u); // controls survive, pending status clears
        EXPECT_EQ(Read(0x40d00010) & ((1u << 9) | (1u << 31)), 0u);
    }

    TEST_F(Pxa270InputTest, DeepSleepDoesNotSampleVddUntilWake) {
        Init();
        Write(0x40f00000, 0x15);
        Sleep(7);
        soc->SetPowerFaultInputs(false, true);
        Advance(1000);
        EXPECT_TRUE(soc->IsSleeping());
        EXPECT_EQ(Read(0x40f00000), 0x15u);
        EXPECT_EQ(Read(0x40f00004) & 4, 0u);
        soc->SetGpioResetInput(true); // ordinary falling GPIO1 wake
        Advance(1);
        EXPECT_TRUE(soc->IsSleeping()); // unresolved supply fault blocks recovery
    }

    TEST_F(Pxa270InputTest, VddFaultWaitsForWakeSupplyTimerAndHandlerSleepRetainsFaultPolicy) {
        Init();
        soc->SetPowerSuppliesStable(false);
        Sleep(3);
        soc->SetGpioResetInput(true); // ordinary GPIO1 wake, GPR_EN is clear
        Advance(1);
        ASSERT_FALSE(soc->IsSleeping());
        soc->SetPowerFaultInputs(false, true);
        Advance(1000);
        EXPECT_FALSE(soc->IsSleeping());
        EXPECT_EQ(Read(0x40f00004) & 4, 0u);
        auto state = Snapshot();
        soc->SetPowerSuppliesStable(true);
        Advance(1);
        EXPECT_TRUE(soc->IsSleeping());
        EXPECT_EQ(Read(0x40f00004) & 4, 4u);
        ASSERT_TRUE(soc->Load(state.size(), state.data()));
        Advance(1000);
        EXPECT_FALSE(soc->IsSleeping());
        soc->SetPowerSuppliesStable(true);
        Advance(1);
        EXPECT_TRUE(soc->IsSleeping());

        Init();
        Write(0x40f00000, 0x15);
        soc->SetPowerFaultInputs(true, false);
        Advance(1);
        ASSERT_FALSE(soc->IsSleeping());
        Write(0x40f0000c, 0x8000000b);
        Sleep(7); // software fault handler enters deep sleep, IDAE still set
        Advance(1);
        EXPECT_TRUE(soc->IsSleeping());
        EXPECT_EQ(Read(0x40f0000c), 3u);
        soc->SetPowerFaultInputs(false, false);
        soc->SetGpioResetInput(true);
        Advance(1);
        ASSERT_FALSE(soc->IsSleeping());
        EXPECT_EQ(Read(0x40f00000), 0x37u);
        EXPECT_NE(Read(0x40d00010) & (1u << 6), 0u); // retained fault status re-drives IRQ
    }

    TEST_F(Pxa270InputTest, FaultWakesStandbyAndSleepBeforeNotificationAndHonorsIvf) {
        for (unsigned mode : {2u, 3u}) {
            Init();
            Write(0x40f00000, 0x15);
            Sleep(mode);
            soc->SetPowerFaultInputs(true, false);
            Advance(1);
            EXPECT_FALSE(soc->IsSleeping());
            Advance(1);
            EXPECT_EQ(Read(0x40f00000), 0x37u);
            EXPECT_NE(Read(0x40d00010) & (1u << 6), 0u);
        }
        Init();
        Write(0x40f00034, 0xcc400000); // IVF ignores VDD while PWR_EN is low
        Sleep(3);
        soc->SetPowerFaultInputs(false, true);
        Advance(1000);
        EXPECT_TRUE(soc->IsSleeping());
        EXPECT_EQ(Read(0x40f00004) & 4, 0u);
        soc->SetPowerFaultInputs(true, true); // battery fault is never masked by IVF
        Advance(1);
        EXPECT_EQ(Read(0x40f00004) & 6, 2u);
    }

    TEST(Pxa270SocTest, HostMuteAndSuspensionDoNotStopAc97Dma) {
        for (unsigned hostMode : {0u, 1u, 2u}) {
            SCOPED_TRACE(hostMode); // audible, muted, suspended
            std::vector<uint32_t> rom(1024, 0xeafffffe);
            SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                       nullptr, 0, -1, 2);
            auto* cpu = soc.GetCpu();
            auto* queue = audioQueueCreate(4096);
            soc.SetAudioQueue(queue);
            soc.SetPcmOutputEnabled(true);
            auto write = [&](uint32_t address, uint32_t value) {
                ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
            };
            auto read = [&](uint32_t address) {
                uint32_t value = 0;
                EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
                return value;
            };
            write(0x4050000c, 2); // AC-link running, DMA enabled
            write(0x40000130, 0x80); // AC97 TX request -> channel 0
            write(0x40000204, 0xa0001000);
            write(0x40000208, 0x40500040);
            write(0x4000020c, 0x9023d000); // 4096 bytes, peripheral flow, end IRQ
            write(0x40000000, 0xc0000000); // RUN, no descriptor
            soc.Run(52000, 52000000);
            ASSERT_TRUE(read(0x40000000) & 0x80000000u);
            soc.SetPcmOutputEnabled(hostMode != 1);
            soc.SetPcmSuspended(hostMode == 2);
            audioQueueClear(queue);
            std::vector<uint8_t> suspendedState;
            if (hostMode == 2) {
                ASSERT_TRUE(soc.Save());
                const auto state = soc.GetSavestate();
                const auto* data = static_cast<const uint8_t*>(state.data);
                suspendedState.assign(data, data + state.size);
            }
            soc.Run(2500000, 52000000); // >1024 codec frames at the normal rate
            EXPECT_EQ(read(0x40000000) & 0x8000000cu, 0xcu);
            if (hostMode != 1)
                EXPECT_GT(audioQueuePendingSamples(queue), 0u);
            else
                EXPECT_EQ(audioQueuePendingSamples(queue), 0u);
            if (hostMode == 2) {
                ASSERT_TRUE(soc.Load(suspendedState.size(), suspendedState.data()));
                soc.Run(2500000, 52000000);
                EXPECT_EQ(read(0x40000000) & 0x8000000cu, 0xcu);
                EXPECT_GT(audioQueuePendingSamples(queue), 0u);
                audioQueueClear(queue);
                audioQueuePush(queue, 0x12345678); // backpressure must preserve queued PCM
                soc.SetPcmSuspended(false);
                uint32_t sample = 0;
                ASSERT_EQ(audioQueuePopChunk(queue, &sample, 1), 1u);
                EXPECT_EQ(sample, 0x12345678u);
                soc.Run(260000, 52000000);
                EXPECT_GT(audioQueuePendingSamples(queue), 0u);
            }
            soc.SetAudioQueue(nullptr);
        }
    }

    class KeyboardWakeSoc : public SocGeneric<KeyboardWakeSoc> {
       public:
        static constexpr auto MEMORY_SYSTEM_KIND = ARM_MEMORY_SYSTEM_MMU;
        PxaIc* ic;
        PxaGpio* gpio;
        PxaPwrClk* power;
        unsigned wakeups = 0;

        KeyboardWakeSoc() {
            cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                          pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), patchDispatch,
                          pacePatch, systemState);
            ic = pxaIcInit(cpu, mem, this, 2);
            gpio = pxaGpioInit(mem, ic, 2);
            power = pxaPwrClkInit(cpu, mem, this, true, ic);
            pxaPwrClkSetGpio(power, gpio);
        }
        void Write(uint32_t address, uint32_t value) {
            ASSERT_TRUE(memAccess(mem, address, 4, true, &value));
        }
        uint32_t Read(uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(memAccess(mem, address, 4, false, &value));
            return value;
        }
        void ConfigureInput(uint32_t pin, uint32_t alt) {
            const uint32_t address = 0x40e00054 + 4 * (pin / 16);
            const uint32_t shift = 2 * (pin % 16);
            Write(address, (Read(address) & ~(3u << shift)) | (alt << shift));
        }
        void EnterPowerMode(uint32_t mode) {
            auto instruction = [](void*, uint32_t address, uint_fast8_t size, bool write,
                                  void* value) {
                if (write || address != 0x100 || size != 4) return false;
                const uint32_t mcr = 0xee070e10;  // MCR p14, 0, r0, c7, c0, 0
                std::memcpy(value, &mcr, sizeof(mcr));
                return true;
            };
            ASSERT_TRUE(memRegionAdd(mem, 0, 0x1000, instruction, nullptr));
            cpuSetReg(cpu, 0, mode);
            cpuSetReg(cpu, 15, 0x100);
            cpuCyclePure(cpu);
        }
        void OnTouch(int, int) {}
        void OnEngageKey(KeyId, bool) {}
        void OnReset() {}
        void OnLoad(SavestateLoader<ChunkType>&) {}
        template <typename T> void OnSave(T&) {}
        uint32_t DispatchTicks(uint32_t, uint32_t) { return 0; }
        uint32_t* GetPendingFrame(uint32_t&, uint32_t&) override { return nullptr; }
        uint32_t* GetCurrentFrame() override { return nullptr; }
        void ResetPendingFrame() override {}
        DeviceType5 GetDeviceType() override { return deviceTypeTX; }
        DisplayMode GetDisplayMode() override { return DisplayMode::mode_320x480; }
        void SuspendTimerInterrupts(bool) override {}
        bool LcdEnabled() override { return true; }
       protected:
        void OnSetFramebufferDirty() override {}
        bool OnSleep() override { return true; }
        void OnEnteredSleep() override { pxaPwrClkCheckKeyboardWake(power); }
        void OnWakeup() override { ++wakeups; }
        void OnSetAudioQueue(AudioQueue*) override {}
        void OnSetPcmOutputEnabled() override {}
        void OnSetPcmSuspended() override {}
        void OnSdInsert() override {}
        void OnSdRemount() override {}
        void OnSdEject() override {}
    };

    struct WakePowerState {
        PxaPwrClk* power;
        template <typename T> void Save(T& state) { pxaPwrClkSave(power, state); }
        void Load(SavestateLoader<ChunkType>& loader) { pxaPwrClkLoad(power, loader); }
    };
    struct GpioPowerState {
        PxaGpio* gpio;
        PxaPwrClk* power;
        template <typename T> void Save(T& state) {
            pxaGpioSave(gpio, state);
            pxaPwrClkSave(power, state);
        }
        void Load(SavestateLoader<ChunkType>& loader) {
            pxaPwrClkLoad(power, loader);
            pxaGpioLoad(gpio, loader);
        }
    };
    struct LegacyGpioPowerState {
        PxaPwrClk* power;
        template <typename T> void Save(T& state) {
            pxaPwrClkSave(power, state);
            auto* chunk = state.GetChunk(ChunkType::pxaGpio, 0);
            SaveChunkHelper helper(*chunk);
            uint32_t empty[8] = {}, direction[4] = {1u << 18};
            helper.DoBuffer32(empty, 4).DoBuffer32(empty, 4).DoBuffer32(empty, 4)
                .DoBuffer32(direction, 4).DoBuffer32(empty, 4).DoBuffer32(empty, 4)
                .DoBuffer32(empty, 4).DoBuffer32(empty, 8);
        }
    };

    TEST(Pxa270SocTest, GpioSleepStateAndHoldCoverAllBanksAndSnapshots) {
        KeyboardWakeSoc soc;
        soc.Write(0x40f00004, 0x20); // Enable normal receivers after reset.
        const uint32_t directions[] = {0x40e0000c, 0x40e00010, 0x40e00014, 0x40e0010c};
        const uint32_t sets[] = {0x40e00018, 0x40e0001c, 0x40e00020, 0x40e00118};
        for (unsigned bank = 0; bank < 4; ++bank) {
            soc.Write(directions[bank], 1u << 18);
            soc.Write(sets[bank], bank & 1 ? 1u << 18 : 0);
            soc.Write(0x40f00020 + 4 * bank, bank & 1 ? 0 : 1u << 18);
        }
        soc.EnterPowerMode(3);
        ASSERT_TRUE(soc.IsSleeping());
        for (unsigned bank = 0; bank < 4; ++bank)
            EXPECT_EQ(pxaGpioGetState(soc.gpio, bank * 32 + 18),
                      bank & 1 ? PxaGpioStateLow : PxaGpioStateHigh);
        GpioPowerState target{soc.gpio, soc.power};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        for (unsigned bank = 0; bank < 4; ++bank) soc.Write(directions[bank], 0);
        for (unsigned bank = 0; bank < 4; ++bank)
            EXPECT_NE(pxaGpioGetState(soc.gpio, bank * 32 + 18), PxaGpioStateHiZ);
        soc.Write(0x40f00004, 0x10);
        EXPECT_EQ(pxaGpioGetState(soc.gpio, 18), PxaGpioStateHiZ);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(pxaGpioGetState(soc.gpio, 18), PxaGpioStateHigh);
    }

    TEST(Pxa270SocTest, GpioReceiverHoldDoesNotBlockTheIndependentWakePath) {
        KeyboardWakeSoc soc;
        soc.Write(0x40e00030, 1u << 18);
        soc.Write(0x40f0001c, 0x8000); // RO must not override a power-on/reset RDH.
        pxaGpioSetState(soc.gpio, 18, true);
        EXPECT_FALSE(soc.Read(0x40e00000) & (1u << 18));
        EXPECT_FALSE(soc.Read(0x40e00048) & (1u << 18));
        soc.Write(0x40f00004, 0x20);
        EXPECT_TRUE(soc.Read(0x40e00000) & (1u << 18));
        pxaGpioSetState(soc.gpio, 18, false);
        pxaGpioSetState(soc.gpio, 18, true);
        EXPECT_TRUE(soc.Read(0x40e00048) & (1u << 18));
        soc.Write(0x40f0001c, 0);
        soc.EnterPowerMode(3);
        EXPECT_FALSE(soc.Read(0x40e00000) & (1u << 18));
        soc.Write(0x40f0001c, 0x8000);
        EXPECT_TRUE(soc.Read(0x40e00000) & (1u << 18)); // RO applies to sleep RDH.
        soc.Write(0x40f0001c, 0);
        soc.Write(0x40f0000c, 1);
        soc.Write(0x40f00010, 1);
        pxaGpioSetState(soc.gpio, 0, true);
        EXPECT_FALSE(soc.IsSleeping()); // Wake detector samples the external pin despite RDH.
        EXPECT_TRUE(soc.Read(0x40f00018) & 1);
    }

    TEST(Pxa270SocTest, FaultDeepSleepRejectsReprogrammedGpio3AndRtcWake) {
        KeyboardWakeSoc soc;
        pxaPwrClkSetFaultInputs(soc.power, true, false);
        pxaPwrClkProcessInputs(soc.power);
        ASSERT_TRUE(soc.IsSleeping());
        pxaPwrClkSetFaultInputs(soc.power, false, false);
        soc.Write(0x40f0000c, 0x8000000b);
        soc.Write(0x40f00010, 0xb);
        pxaGpioSetState(soc.gpio, 3, true);
        pxaPwrClkRtcMatch(soc.power);
        EXPECT_TRUE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(0x40f00018), 0u);
        pxaGpioSetState(soc.gpio, 0, true);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(0x40f00018), 1u);
    }

    TEST(Pxa270SocTest, GpioHoldSurvivesSleepExitResetUntilReleasedOrOverridden) {
        for (unsigned mode : {2u, 3u}) for (bool automatic : {false, true}) {
            SCOPED_TRACE(mode);
            SCOPED_TRACE(automatic);
            std::vector<uint32_t> rom(1024, 0xeafffffe);
            rom[0x100 / 4] = 0xee070e10;
            SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                       nullptr, 0, -1, 2);
            auto* cpu = soc.GetCpu();
            auto write = [&](uint32_t address, uint32_t value) {
                ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
            };
            auto read = [&](uint32_t address) {
                uint32_t value = 0;
                EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
                return value;
            };
            write(0x40f00004, 0x30);
            write(0x40f0001c, automatic ? 0x4000 : 0);
            write(0x40e0000c, 1u << 18);
            write(0x40f00020, 1u << 18); // Sleep drives high; standby must retain low.
            cpuSetReg(cpu, 0, mode);
            cpuSetReg(cpu, 15, 0x100);
            soc.Run(1000, 52000000);
            ASSERT_TRUE(soc.IsSleeping());
            ASSERT_TRUE(soc.Save());
            auto state = soc.GetSavestate();
            const auto* data = static_cast<const uint8_t*>(state.data);
            std::vector<uint8_t> snapshot(data, data + state.size);
            ASSERT_TRUE(soc.Load(snapshot.size(), snapshot.data()));
            soc.Wakeup(PXA_I_GPIO_0);
            soc.Run(1000, 52000000);
            write(0x40f00004, 0x20); // Enable receivers without releasing output hold.
            EXPECT_EQ(!!(read(0x40f00004) & 0x10), !automatic);
            EXPECT_EQ(!!(read(0x40e00000) & (1u << 18)), !automatic && mode == 3);
            write(0x40e0000c, 1u << 18);
            write(mode == 2 ? 0x40e00018 : 0x40e00024, 1u << 18);
            EXPECT_EQ(!!(read(0x40e00000) & (1u << 18)), automatic ? mode == 2 : mode == 3);
            write(0x40f00004, 0x10);
            EXPECT_EQ(!!(read(0x40e00000) & (1u << 18)), mode == 2);
        }
    }

    TEST(Pxa270SocTest, EveryValidGpioWakeMuxSelectionHandlesBothEdges) {
        const unsigned pins[] = {38, 53, 40, 36};
        for (unsigned mode : {2u, 3u, 7u}) for (unsigned selection = 1; selection <= 4; ++selection)
            for (bool rising : {false, true}) {
                SCOPED_TRACE(mode);
                SCOPED_TRACE(selection);
                SCOPED_TRACE(rising);
                KeyboardWakeSoc soc;
                soc.Write(0x40f0000c, selection << 16);
                for (auto pin : pins) pxaGpioSetState(soc.gpio, pin, !rising);
                soc.EnterPowerMode(mode);
                pxaGpioSetState(soc.gpio, pins[selection % 4], rising);
                EXPECT_TRUE(soc.IsSleeping());
                pxaGpioSetState(soc.gpio, pins[selection - 1], rising);
                EXPECT_EQ(soc.IsSleeping(), mode == 7);
                EXPECT_EQ(!!(soc.Read(0x40f00018) & (1u << 17)), mode != 7);
            }
    }

    TEST(Pxa270SocTest, GpioWakeMuxDisabledAndReservedSelectionsCannotWake) {
        for (unsigned selection : {0u, 5u, 6u, 7u}) {
            SCOPED_TRACE(selection);
            KeyboardWakeSoc soc;
            soc.Write(0x40f0000c, selection << 16);
            soc.EnterPowerMode(3);
            for (unsigned pin : {38u, 53u, 40u, 36u}) {
                pxaGpioSetState(soc.gpio, pin, true);
                pxaGpioSetState(soc.gpio, pin, false);
            }
            EXPECT_TRUE(soc.IsSleeping());
            EXPECT_EQ(soc.Read(0x40f00018), 0u);
        }
    }

    TEST(Pxa270SocTest, DirectGpioAndMux3WakeRespectPowerModesAndEdgeMasks) {
        for (unsigned mode : {2u, 3u, 7u})
            for (unsigned pin : {0u, 1u, 3u, 4u, 9u, 10u, 11u, 12u, 13u, 14u,
                                 15u, 35u, 31u, 113u}) for (bool rising : {false, true}) {
                SCOPED_TRACE(mode);
                SCOPED_TRACE(pin);
                SCOPED_TRACE(rising);
                KeyboardWakeSoc soc;
                const bool mux = pin == 31 || pin == 113;
                const uint32_t event = mux ? 1u << 20 : 1u << (pin == 35 ? 24 : pin);
                const uint32_t enable = mux ? (pin == 31 ? 1u : 2u) << 19 : event;
                soc.Write(0x40f0000c, enable);
                soc.Write(0x40f00010, rising ? event : 0);
                soc.Write(0x40f00014, rising ? 0 : event);
                pxaGpioSetState(soc.gpio, pin, !rising);
                soc.EnterPowerMode(mode);
                pxaGpioSetState(soc.gpio, pin, rising);
                const bool allowed = mode != 7 || pin == 0 || pin == 1 || pin == 3;
                EXPECT_EQ(soc.IsSleeping(), !allowed);
                EXPECT_EQ(!!(soc.Read(0x40f00018) & event), allowed);
            }
    }

    TEST(Pxa270SocTest, PiWakeSourcesRequireAnActiveIslandAndEnableOutsideDeepSleep) {
        for (unsigned mode : {2u, 3u, 7u}) for (unsigned pi : {0u, 1u, 2u}) {
            if (mode == 7 && pi == 2) continue;
            for (bool enabled : {false, true})
                for (unsigned source : {PXA_I_TIMR0, PXA_I_TIMR1, PXA_I_TIMR2, PXA_I_TIMR3,
                                        PXA_I_TIMR4_11, PXA_I_PWR_I2C, PXA_I_DMA}) {
                    SCOPED_TRACE(mode);
                    SCOPED_TRACE(pi);
                    SCOPED_TRACE(enabled);
                    SCOPED_TRACE(source);
                    KeyboardWakeSoc soc;
                    soc.Write(0x40f0000c, enabled ? 1u << 30 : 0);
                    soc.Write(mode == 2 ? 0x40f00038 : 0x40f00034, pi << 2);
                    soc.EnterPowerMode(mode);
                    pxaPwrClkPiInterrupt(soc.power, source);
                    const bool allowed = mode != 7 && pi == 2 && enabled && source != PXA_I_DMA;
                    EXPECT_EQ(soc.IsSleeping(), !allowed);
                    EXPECT_EQ(!!(soc.Read(0x40f00018) & (1u << 30)), allowed);
                }
        }
    }

    TEST(Pxa270SocTest, RtcWakeEnableAppliesToStandbySleepAndDeepSleep) {
        for (unsigned mode : {2u, 3u, 7u}) for (bool enabled : {false, true}) {
            KeyboardWakeSoc soc;
            soc.Write(0x40f0000c, enabled ? 1u << 31 : 0);
            soc.EnterPowerMode(mode);
            pxaPwrClkRtcMatch(soc.power);
            EXPECT_EQ(soc.IsSleeping(), !enabled);
            EXPECT_EQ(!!(soc.Read(0x40f00018) & (1u << 31)), enabled);
        }
    }

    TEST(Pxa270SocTest, MslWakeUsesOnlyTheEnabledRisingEdgeOutsideDeepSleep) {
        for (unsigned mode : {2u, 3u, 7u}) for (bool enabled : {false, true})
            for (bool rising : {false, true}) {
                KeyboardWakeSoc soc;
                soc.Write(0x40f0000c, enabled ? 1u << 25 : 0);
                pxaGpioSetState(soc.gpio, 83, !rising);
                soc.EnterPowerMode(mode);
                pxaGpioSetState(soc.gpio, 83, rising);
                const bool expected = mode != 7 && enabled && rising;
                EXPECT_EQ(soc.IsSleeping(), !expected);
                EXPECT_EQ(!!(soc.Read(0x40f00018) & (1u << 25)), expected);
            }
    }

    TEST(Pxa270SocTest, UsimDetectStatusTogglesAndWakeRequiresBothEnables) {
        {
            KeyboardWakeSoc soc;
            soc.Write(0x40f0004c, 1);
            pxaGpioSetState(soc.gpio, 116, true);
            EXPECT_EQ(soc.Read(0x40f0004c), 0x21u);
            pxaGpioSetState(soc.gpio, 116, true); // No edge, no second toggle.
            EXPECT_EQ(soc.Read(0x40f0004c), 0x21u);
            pxaGpioSetState(soc.gpio, 116, false);
            EXPECT_EQ(soc.Read(0x40f0004c), 1u);
        }
        for (unsigned mode : {2u, 3u, 7u}) for (bool wake : {false, true})
            for (bool detect : {false, true}) for (bool rising : {false, true}) {
                KeyboardWakeSoc soc;
                soc.Write(0x40f0000c, wake ? 1u << 23 : 0);
                pxaGpioSetState(soc.gpio, 116, !rising);
                soc.Write(0x40f0004c, (detect ? 1 : 0) | (rising ? 0 : 0x20));
                soc.EnterPowerMode(mode);
                pxaGpioSetState(soc.gpio, 116, rising);
                const bool expected = mode != 7 && wake && detect;
                EXPECT_EQ(soc.IsSleeping(), !expected);
                EXPECT_EQ(!!(soc.Read(0x40f00018) & (1u << 23)), expected);
                if (mode != 7)
                    EXPECT_EQ(!!(soc.Read(0x40f0004c) & 0x20), detect ? rising : !rising);
            }
    }

    TEST(Pxa270SocTest, KeypadWakeRespectsThePhysicalHeldColumnLevel) {
        for (unsigned mode : {2u, 3u}) for (bool sleepColumnHigh : {false, true}) {
            SCOPED_TRACE(mode);
            SCOPED_TRACE(sleepColumnHigh);
            std::vector<uint32_t> rom(1024, 0xeafffffe);
            rom[0x100 / 4] = 0xee070e10;
            SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                       nullptr, 0, -1, 2);
            auto* cpu = soc.GetCpu();
            auto write = [&](uint32_t address, uint32_t value) {
                ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
            };
            auto read = [&](uint32_t address) {
                uint32_t value = 0;
                EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
                return value;
            };
            write(0x40f00004, 0x30);
            write(0x40e0006c, (1u << 8) | (2u << 14));
            write(0x40e0010c, 1u << 7);
            write(0x40f0002c, sleepColumnHigh ? 1u << 7 : 0);
            write(0x40f00050, 1u << 17);
            write(0x41500000, (1u << 12) | (1u << 13));
            EXPECT_TRUE(read(0x40e00100) & (1u << 7)); // Active keypad output, not GPIO latch.
            cpuSetReg(cpu, 0, mode);
            cpuSetReg(cpu, 15, 0x100);
            soc.Run(1000, 52000000);
            soc.KeyDown(keyIdPower);
            soc.Run(150000, 3250000);
            const bool wake = mode == 2 || sleepColumnHigh;
            EXPECT_EQ(soc.IsSleeping(), !wake);
            EXPECT_EQ(!!(read(0x40f00054) & (1u << 17)), wake);
            if (!wake) {
                soc.Wakeup(PXA_I_GPIO_0);
                soc.Run(1000, 3250000);
                write(0x40f00004, 0x20);
                write(0x40e0006c, (1u << 8) | (2u << 14));
                write(0x40e0010c, 1u << 7);
                write(0x41500000, (1u << 12) | (1u << 13));
                EXPECT_FALSE(read(0x40e00100) & (1u << 4)); // Column still held low.
                write(0x40f00004, 0x10);
                EXPECT_TRUE(read(0x40e00100) & (1u << 4)); // Already-closed key now drives row.
            }
        }
    }

    TEST(Pxa270SocTest, GpioOutputNotificationsPreserveReentrantInputChanges) {
        KeyboardWakeSoc soc;
        struct Client {
            PxaGpio* gpio;
            unsigned calls = 0;
            static void Changed(void* data, uint32_t, bool, bool level) {
                auto* client = static_cast<Client*>(data);
                // Bound the old implementation's recursive notification so the
                // regression reports the defect without overflowing the stack.
                if (++client->calls == 1) pxaGpioSetState(client->gpio, 19, level);
            }
        } client{soc.gpio};
        soc.Write(0x40f00004, 0x20);
        soc.Write(0x40e0000c, 1u << 18);
        pxaGpioSetNotif(soc.gpio, 18, Client::Changed, &client);
        soc.Write(0x40e00018, 1u << 18);
        EXPECT_EQ(client.calls, 1u);
        EXPECT_EQ(soc.Read(0x40e00000) & (3u << 18), 3u << 18);
        client.calls = 0;
        soc.Write(0x40e00024, 1u << 18);
        EXPECT_EQ(client.calls, 1u);
        EXPECT_EQ(soc.Read(0x40e00000) & (3u << 18), 0u);
    }

    TEST(Pxa270SocTest, LegacySleepingGpioSnapshotReconstructsTheNewHoldState) {
        KeyboardWakeSoc soc;
        soc.Write(0x40e0000c, 1u << 18);
        soc.Write(0x40f00020, 1u << 18);
        soc.EnterPowerMode(3);
        LegacyGpioPowerState legacy{soc.power};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(legacy));
        GpioPowerState target{soc.gpio, soc.power};
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(pxaGpioGetState(soc.gpio, 18), PxaGpioStateHigh);
        soc.Write(0x40e0000c, 0);
        EXPECT_EQ(pxaGpioGetState(soc.gpio, 18), PxaGpioStateHigh);
        soc.Write(0x40f00004, 0x10);
        EXPECT_EQ(pxaGpioGetState(soc.gpio, 18), PxaGpioStateHiZ);
    }

    TEST(Pxa270SocTest, StandbyGatesWorkAndOnlyPowerWakeResumesExecution) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        rom[0x100 / 4] = 0xee070e10;      // MCR p14, 0, r0, c7, c0, 0
        rom[0x104 / 4] = 0xe3a02077;      // MOV r2, #0x77
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        write(0x40f00038, 0x100);  // retain SRAM bank 0, power down PI domain
        write(0x40a00010, 0x12340000);
        write(0x5c000000, 0x12345678);
        write(0x5c010000, 0x87654321);
        cpuSetReg(cpu, 0, 2);
        cpuSetReg(cpu, 15, 0x100);
        soc.Run(1000, 52000000);
        ASSERT_TRUE(soc.IsSleeping());
        EXPECT_TRUE(read(0x40f00004) & 8);  // PSSR.STS
        EXPECT_EQ(read(0x5c000000), 0x12345678u);
        EXPECT_EQ(read(0x5c010000), 0u);
        const uint32_t timer = read(0x40a00010);
        write(0x40100010, 8);  // UART OUT2
        write(0x40100004, 0x42);  // pending transmit interrupt
        EXPECT_TRUE(soc.IsSleeping());
        soc.Run(5200000, 52000000);
        EXPECT_TRUE(soc.IsSleeping());
        EXPECT_EQ(read(0x40a00010), timer);
        soc.Wakeup(PXA_I_GPIO_0);  // an enabled power-manager wake event
        soc.Run(1000, 52000000);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 0x77u);
        EXPECT_LT(read(0x40a00010), 100u);  // powered-off PI timer reset on exit
        EXPECT_FALSE(read(0x40f00030) & 4);  // standby does not reset the CPU
    }

    TEST(Pxa270SocTest, SleepExitResetsCpuAndRetainsConfiguredDomainsAcrossSnapshot) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        rom[0x100 / 4] = 0xee070e10;  // MCR p14, 0, r0, c7, c0, 0
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        write(0x40f00008, 0xdeadbeef);  // PSPR
        write(0x40f0000c, 0x80000001);  // RTC and GPIO0 wake
        write(0x40f0001c, 0x40);        // retain power I2C settings
        write(0x40f00034, 0x104);       // retain SRAM bank 0 and PI state
        write(0x40f00040, 0x123);
        write(0x40f00080, 0x456);
        write(0x40a00010, 0x12340000);
        write(0x5c000000, 0x12345678);
        write(0x5c010000, 0x87654321);
        systemStateSetUiInitialized(soc.GetSystemState(), true);
        cpuSetReg(cpu, 3, 0xcafebabe);
        cpuSetReg(cpu, 0, 3);
        cpuSetReg(cpu, 15, 0x100);
        soc.Run(1000, 52000000);
        ASSERT_TRUE(soc.IsSleeping());
        EXPECT_TRUE(read(0x40f00004) & 1);
        EXPECT_FALSE(read(0x40f00030) & 4);  // reset occurs on wake
        const uint32_t timer = read(0x40a00010);
        ASSERT_TRUE(soc.Save());
        Buffer saved = soc.GetSavestate();
        auto* snapshotData = static_cast<uint8_t*>(saved.data);
        std::vector<uint8_t> snapshot(snapshotData, snapshotData + saved.size);
        ASSERT_TRUE(soc.Load(snapshot.size(), snapshot.data()));
        ASSERT_TRUE(soc.IsSleeping());
        soc.Run(5200000, 52000000);
        EXPECT_EQ(read(0x40a00010), timer);
        soc.Wakeup(PXA_I_GPIO_0);
        ASSERT_TRUE(soc.Save());  // the pending reset is itself persistent
        saved = soc.GetSavestate();
        snapshotData = static_cast<uint8_t*>(saved.data);
        snapshot.assign(snapshotData, snapshotData + saved.size);
        ASSERT_TRUE(soc.Load(snapshot.size(), snapshot.data()));
        soc.Run(1000, 52000000);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_TRUE(read(0x40f00030) & 4);
        EXPECT_EQ(read(0x40f00008), 0xdeadbeefu);
        EXPECT_EQ(read(0x40f0000c), 0x80000001u);
        EXPECT_EQ(read(0x40f00040), 0x123u);
        EXPECT_EQ(read(0x40f00080), 0x456u);
        EXPECT_GE(read(0x40a00010), timer);
        EXPECT_LT(read(0x40a00010) - timer, 100u);
        EXPECT_EQ(read(0x5c000000), 0x12345678u);
        EXPECT_EQ(read(0x5c010000), 0u);
        EXPECT_NE(cpuGetRegExternal(cpu, 3), 0xcafebabeu);
        EXPECT_TRUE(systemStateIsUiInitialized(soc.GetSystemState()));
    }

    TEST(Pxa270SocTest, LowPowerExitIndependentlyRetainsTimerPowerI2cAndSramAcrossRestore) {
        for (unsigned mode : {2u, 3u, 7u}) {
            SCOPED_TRACE(mode);
            for (unsigned pi : {0u, 1u, 2u}) {
                if (mode == 7 && pi == 2) continue; // SL_PI=2 is forbidden in deep sleep.
                SCOPED_TRACE(pi);
                for (bool keepI2c : {false, true}) {
                    SCOPED_TRACE(keepI2c);
                    std::vector<uint32_t> rom(1024, 0xeafffffe);
                    rom[0x100 / 4] = 0xee070e10;
                    SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                               nullptr, 0, -1, 2);
                    auto* cpu = soc.GetCpu();
                    auto write = [&](uint32_t address, uint32_t value) {
                        ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
                    };
                    auto read = [&](uint32_t address) {
                        uint32_t value = 0;
                        EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
                        return value;
                    };
                    const unsigned banks = mode == 7 ? 0 : keepI2c ? 0xa : 0x5;
                    write(0x40f00000, 5); // Enable fault aborts, as required for SRAM retention.
                    write(0x40f0001c, keepI2c ? 0x40 : 0);
                    write(mode == 2 ? 0x40f00038 : 0x40f00034, (pi << 2) | (banks << 8));
                    write(0x40f00040, 0x123);
                    write(0x40f00080, 0x456);
                    write(0x40f001a0, 0x55); // PWR_I2C slave address.
                    write(0x40f00188, 0xa6); // PWR_I2C data buffer.
                    write(0x40a00010, 0x12340000);
                    write(0x40f00020, 0xdeadbeef); // PGSR resets independently of output hold.
                    write(0x40f00030, 0xf);
                    for (unsigned bank = 0; bank < 4; ++bank)
                        write(0x5c000000 + bank * 0x10000, 0x12345670 + bank);
                    cpuSetReg(cpu, 3, 0xcafebabe);
                    cpuSetReg(cpu, 0, mode);
                    cpuSetReg(cpu, 15, 0x100);
                    soc.Run(1000, 52000000);
                    ASSERT_TRUE(soc.IsSleeping());
                    const uint32_t before = read(0x40a00010);
                    ASSERT_TRUE(soc.Save());
                    const auto state = soc.GetSavestate();
                    const auto* data = static_cast<const uint8_t*>(state.data);
                    std::vector<uint8_t> snapshot(data, data + state.size);
                    ASSERT_TRUE(soc.Load(snapshot.size(), snapshot.data()));
                    soc.Run(520000, 52000000);
                    const uint32_t after = read(0x40a00010);
                    // Timer updates may be batched until wake when no match is enabled.
                    if (pi != 2) EXPECT_EQ(after, before);
                    soc.Wakeup(PXA_I_GPIO_0);
                    soc.Run(1000, 52000000);
                    EXPECT_FALSE(soc.IsSleeping());
                    EXPECT_EQ(read(0x40f00030) & 0xf, mode == 2 ? 0u : 4u);
                    if (mode == 2) EXPECT_EQ(cpuGetRegExternal(cpu, 3), 0xcafebabeu);
                    else EXPECT_NE(cpuGetRegExternal(cpu, 3), 0xcafebabeu);
                    if (pi == 2) EXPECT_GT(read(0x40a00010) - before, 30000u);
                    else if (pi) EXPECT_GE(read(0x40a00010), after);
                    else EXPECT_LT(read(0x40a00010), 100u);
                    const bool retainedI2c = mode == 2 ? pi != 0 : keepI2c;
                    EXPECT_EQ(read(0x40f001a0), retainedI2c ? 0x55u : 0u);
                    EXPECT_EQ(read(0x40f00188), retainedI2c ? 0xa6u : 0u);
                    EXPECT_EQ(read(0x40f00040), retainedI2c ? 0x123u : 0u);
                    EXPECT_EQ(read(0x40f00080), retainedI2c ? 0x456u : 0u);
                    EXPECT_EQ(read(0x40f00020), mode == 2 ? 0xdeadbeefu : 0u);
                    for (unsigned bank = 0; bank < 4; ++bank)
                        EXPECT_EQ(read(0x5c000000 + bank * 0x10000),
                                  banks & (1u << bank) ? 0x12345670u + bank : 0u);
                }
            }
        }
    }

    TEST(Pxa270SocTest, StandbyResumesAc97DmaButSleepExitResetsTheTransferAcrossRestore) {
        for (unsigned mode : {2u, 3u}) {
            SCOPED_TRACE(mode);
            std::vector<uint32_t> rom(1024, 0xeafffffe);
            rom[0x100 / 4] = 0xee070e10;
            SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                       nullptr, 0, -1, 2);
            auto* cpu = soc.GetCpu();
            auto write = [&](uint32_t address, uint32_t value) {
                ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
            };
            auto read = [&](uint32_t address) {
                uint32_t value = 0;
                EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
                return value;
            };
            write(0x4050000c, 2); // AC-link running, DMA enabled.
            write(0x40000130, 0x80);
            write(0x40000204, 0xa0001000);
            write(0x40000208, 0x40500040);
            write(0x4000020c, 0x9023d000); // 4096 bytes, peripheral flow, ENDIRQEN.
            write(0x40000000, 0xc0000000);
            soc.Run(52000, 52000000);
            ASSERT_TRUE(read(0x40000000) & 0x80000000);
            cpuSetReg(cpu, 0, mode);
            cpuSetReg(cpu, 15, 0x100);
            soc.Run(1000, 52000000);
            ASSERT_TRUE(soc.IsSleeping());
            const uint32_t remaining = read(0x4000020c) & 0x1fff;
            ASSERT_GT(remaining, 0u);
            ASSERT_TRUE(soc.Save());
            const auto state = soc.GetSavestate();
            const auto* data = static_cast<const uint8_t*>(state.data);
            std::vector<uint8_t> snapshot(data, data + state.size);
            ASSERT_TRUE(soc.Load(snapshot.size(), snapshot.data()));
            soc.Run(2500000, 52000000);
            EXPECT_EQ(read(0x4000020c) & 0x1fff, remaining); // Neither FIFO nor DMA clocks run.
            soc.Wakeup(PXA_I_GPIO_0);
            soc.Run(2500000, 52000000);
            if (mode == 2) {
                EXPECT_EQ(read(0x40000000) & 0x8000000c, 0xcu); // Resume to completion.
                EXPECT_EQ(read(0x4000020c) & 0x1fff, 0u);
                EXPECT_FALSE(read(0x40f00030) & 4);
            } else {
                EXPECT_FALSE(read(0x40000000) & 0x80000004); // Reset, not a false completion.
                EXPECT_EQ(read(0x40000130), 0u);
                EXPECT_EQ(read(0x4000020c), 0u);
                EXPECT_TRUE(read(0x40f00030) & 4);
            }
        }
    }

    TEST(Pxa270SocTest, VoltageChangeBitDoesNotRequestDeepIdle) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        rom[0x100 / 4] = 0xee070e10;
        rom[0x104 / 4] = 0xe3a02055;
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                   nullptr, 0, -1, 2);
        cpuSetReg(soc.GetCpu(), 0, 8);
        cpuSetReg(soc.GetCpu(), 15, 0x100);
        soc.Run(1000, 52000000);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(cpuGetRegExternal(soc.GetCpu(), 2), 0x55u);
    }

    TEST(Pxa270SocTest, StandbyPiTimerWakesEvenWhenInterruptControllerMasksIt) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        rom[0x100 / 4] = 0xee070e10;
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        write(0x40f00038, 8);           // PI domain active
        write(0x40f0000c, 1u << 30);    // PI wake enabled
        write(0x40d00014, 1);           // respect interrupt-controller mask
        write(0x40a00000, read(0x40a00010) + 10000);
        write(0x40a0001c, 1);           // timer 0 interrupt enabled
        cpuSetReg(cpu, 0, 2);
        cpuSetReg(cpu, 15, 0x100);
        soc.Run(1000, 52000000);
        ASSERT_TRUE(soc.IsSleeping());
        soc.Run(200000, 52000000);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_TRUE(read(0x40f00018) & (1u << 30));
    }

    TEST(Pxa270SocTest, SleepAndDeepSleepExitOnPhysicalPowerKey) {
        for (uint32_t mode : {3u, 7u}) {
            SCOPED_TRACE(mode);
            std::vector<uint32_t> rom(1024, 0xeafffffe);
            rom[0x100 / 4] = 0xee070e10;
            SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                       nullptr, 0, -1, 2);
            ArmCpu* cpu = soc.GetCpu();
            auto read = [&](uint32_t address) {
                uint32_t value = 0;
                EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
                return value;
            };
            auto write = [&](uint32_t address, uint32_t value) {
                ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
            };
            // Both boards wire power to keypad row 0 / column 0.
            write(0x40e0006c, (1u << 8) | (2u << 14));
            write(0x40e0010c, 1u << 7);
            write(0x40f0002c, 1u << 7); // Hold column high so a key can drive the wake input.
            write(0x40f00050, 1u << 17);
            write(0x41500000, (1u << 12) | (1u << 13));
            cpuSetReg(cpu, 0, mode);
            cpuSetReg(cpu, 15, 0x100);
            soc.Run(1000, 3250000);
            ASSERT_TRUE(soc.IsSleeping());
            soc.KeyDown(keyIdPower);
            soc.Run(150000, 3250000);
            if (mode == 7) {
                EXPECT_TRUE(soc.IsSleeping());  // keypad is not a deep-sleep wake source
                soc.Wakeup(PXA_I_RTC_ALM);
                soc.Run(1000, 3250000);
            }
            EXPECT_FALSE(soc.IsSleeping());
            EXPECT_TRUE(read(0x40f00030) & 4);
            if (mode == 3) EXPECT_TRUE(read(0x40f00054) & (1u << 17));
            EXPECT_EQ(bool(read(0x40f00004) & 1), mode == 3);
        }
    }

    TEST(Pxa270SocTest, DeepSleepIgnoresHeldKeypadWhenUnrelatedGpioChanges) {
        KeyboardWakeSoc soc;
        constexpr uint32_t pwer = 0x40f0000c, prer = 0x40f00010;
        constexpr uint32_t pedr = 0x40f00018, pkwr = 0x40f00050, pksr = 0x40f00054;
        soc.ConfigureInput(13, 2);  // keyboard input corresponding to PKWR bit 0
        soc.Write(pkwr, 1);
        soc.Write(pwer, 0);         // reset enables GPIO0/1 wake
        pxaGpioSetState(soc.gpio, 0, false);
        soc.EnterPowerMode(7);
        ASSERT_TRUE(soc.IsSleeping());
        pxaGpioSetState(soc.gpio, 13, true);
        pxaGpioSetState(soc.gpio, 0, true);  // GPIO0 wake has not been enabled
        EXPECT_TRUE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(pksr), 0u);
        EXPECT_EQ(soc.Read(pedr), 0u);

        soc.Write(pwer, 1);
        soc.Write(prer, 1);
        pxaGpioSetState(soc.gpio, 0, false);
        pxaGpioSetState(soc.gpio, 0, true);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(pksr), 0u);
        EXPECT_EQ(soc.Read(pedr) & 1, 1u);
    }

    TEST(Pxa270SocTest, PhysicalPowerKeyRemainsHeldAcrossSleepExitReset) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        rom[0x100 / 4] = 0xee070e10; // enter sleep
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * 4,
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        write(0x40e0006c, (1u << 8) | (2u << 14)); // row 0, column 0
        write(0x40e0010c, 1u << 7);
        write(0x40f0002c, 1u << 7); // Sleep-state column drive is required for keyboard wake.
        write(0x40f00050, 1u << 17);  // keyboard input GPIO100 wakes sleep
        write(0x41500000, (1u << 12) | (1u << 13));
        cpuSetReg(cpu, 0, 3);
        cpuSetReg(cpu, 15, 0x100);
        soc.Run(1000, 3250000);
        ASSERT_TRUE(soc.IsSleeping());
        soc.KeyDown(keyIdPower);
        soc.Run(150000, 3250000);
        ASSERT_FALSE(soc.IsSleeping());
        EXPECT_TRUE(read(0x40f00030) & 4);  // sleep-exit reset occurred

        write(0x41500000, (1u << 12) | (1u << 13)); // manual scan, column 0
        EXPECT_EQ(read(0x41500018) & 1, 1u); // physical switch is still pressed
        soc.JamKey(keyIdPower, 1);
        soc.Run(150000, 3250000);
        EXPECT_EQ(read(0x41500018) & 1, 1u); // timed release cannot override the hold
        soc.KeyUp(keyIdPower);
        soc.Run(150000, 3250000);
        EXPECT_EQ(read(0x41500018) & 1, 0u);
    }

    TEST(Pxa270SocTest, HeldPhysicalButtonsSurviveHostAndWatchdogResetsOnBothPalms) {
        for (auto device : {deviceTypeZire72, deviceTypeTX}) {
            SCOPED_TRACE(device);
            for (bool watchdog : {false, true}) {
                SCOPED_TRACE(watchdog);
                std::vector<uint32_t> rom(1024, 0xeafffffe);
                SocPXA soc(device, 16u << 20, rom.data(), rom.size() * 4,
                           nullptr, 0, -1, 2);
                auto* cpu = soc.GetCpu();
                auto write = [&](uint32_t address, uint32_t value) {
                    ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
                };
                auto read = [&](uint32_t address) {
                    uint32_t value = 0;
                    EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
                    return value;
                };
                soc.KeyDown(keyIdPower);
                soc.KeyDown(keyIdHard2); // Rows 0 and 1 of column 0 on both Palms.
                soc.Run(400000, 3250000); // Drain both queued key events.
                write(0x41500000, (1u << 26) | (1u << 12) | (1u << 13));
                ASSERT_EQ(read(0x41500018) & 3, 3u);
                if (watchdog) {
                    write(0x40f00030, 0xf);
                    write(0x40a0000c, read(0x40a00010) + 3);
                    write(0x40a00018, 1);
                    soc.Run(100, 3250000);
                    EXPECT_EQ(read(0x40f00030) & 0xf, 2u);
                } else {
                    soc.Reset();
                }
                write(0x41500000, (1u << 26) | (1u << 12) | (1u << 13));
                EXPECT_EQ(read(0x41500018) & 3, 3u); // Reset cannot open held physical switches.
                soc.KeyUp(keyIdPower);
                soc.Run(150000, 3250000);
                EXPECT_EQ(read(0x41500018) & 3, 2u);
                soc.KeyUp(keyIdHard2);
                soc.Run(150000, 3250000);
                EXPECT_EQ(read(0x41500018) & 3, 0u);
            }
        }
    }

    TEST(Pxa270SocTest, KeypadWakeUsesEnabledHighKeyboardInputAndLatchesStatus) {
        KeyboardWakeSoc soc;
        constexpr uint32_t pkwr = 0x40f00050, pksr = 0x40f00054;
        struct Pin { uint32_t number, alt, bit; };
        for (auto pin : {Pin{13, 2, 0}, Pin{34, 2, 3}, Pin{95, 3, 12}, Pin{102, 1, 19}}) {
            SCOPED_TRACE(pin.number);
            soc.ConfigureInput(pin.number, pin.alt);
            soc.Write(pkwr, 1u << pin.bit);
            pxaGpioSetState(soc.gpio, pin.number, false);
            soc.Sleep();
            ASSERT_TRUE(soc.IsSleeping());
            pxaGpioSetState(soc.gpio, pin.number, true);
            EXPECT_FALSE(soc.IsSleeping());
            EXPECT_EQ(soc.Read(pksr), 1u << pin.bit);
            EXPECT_EQ(soc.Read(pkwr), 1u << pin.bit);

            WakePowerState target{soc.power};
            Savestate<ChunkType> state;
            ASSERT_TRUE(state.Save(target));
            soc.Write(pksr, 1u << pin.bit);
            EXPECT_EQ(soc.Read(pksr), 0u);
            EXPECT_EQ(soc.Read(pkwr), 1u << pin.bit);
            SavestateLoader<ChunkType> loader;
            ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
            EXPECT_EQ(soc.Read(pksr), 1u << pin.bit);
            soc.Write(pksr, 1u << pin.bit);
            soc.Sleep(); // already-high enabled level wakes immediately
            EXPECT_FALSE(soc.IsSleeping());
            EXPECT_EQ(soc.Read(pksr), 1u << pin.bit);
            soc.Write(pksr, 1u << pin.bit);
            pxaGpioSetState(soc.gpio, pin.number, false);
        }

        soc.ConfigureInput(13, 1); // non-keyboard alternate function
        soc.Write(pkwr, 1);
        soc.Sleep();
        pxaGpioSetState(soc.gpio, 13, true);
        EXPECT_TRUE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(pksr), 0u);
        soc.Wakeup(0);
        pxaGpioSetState(soc.gpio, 13, false);
        soc.ConfigureInput(13, 2);
        soc.Write(0x40e0000c, 1u << 13); // output, not a wake input
        soc.Sleep();
        pxaGpioSetState(soc.gpio, 13, true);
        EXPECT_TRUE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(pksr), 0u);
        soc.Wakeup(0);
    }

    TEST(Pxa270SocTest, GpioWakeUsesEdgeEnableMuxAndWriteOneToClearStatus) {
        KeyboardWakeSoc soc;
        constexpr uint32_t pwer = 0x40f0000c, prer = 0x40f00010;
        constexpr uint32_t pfer = 0x40f00014, pedr = 0x40f00018;
        pxaGpioSetState(soc.gpio, 0, true);
        soc.Write(pwer, 1);
        soc.Write(prer, 0);
        soc.Write(pfer, 0);
        soc.Sleep();
        pxaGpioSetState(soc.gpio, 0, false);
        EXPECT_TRUE(soc.IsSleeping());
        soc.Wakeup(0);
        pxaGpioSetState(soc.gpio, 0, true);
        soc.Write(pfer, 1);
        soc.Sleep();
        pxaGpioSetState(soc.gpio, 0, false);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(pedr), 1u);
        soc.Write(pedr, 1);
        EXPECT_EQ(soc.Read(pedr), 0u);

        soc.Write(pwer, 1u << 16); // WEMUX2 selects GPIO38; both edges wake
        soc.Sleep();
        pxaGpioSetState(soc.gpio, 38, true);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(pedr), 1u << 17);
        soc.Write(pedr, 1u << 17);

        soc.ConfigureInput(38, 2); // keyboard input, selected by both wake paths
        pxaGpioSetState(soc.gpio, 38, false);
        soc.Write(0x40f00050, 1u << 6);
        soc.Sleep();
        pxaGpioSetState(soc.gpio, 38, true);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(soc.Read(pedr), 1u << 17);
        EXPECT_EQ(soc.Read(0x40f00054), 1u << 6);

        // Reserved GPIO bits must never index beyond the 121 physical pins.
        soc.Write(0x40e0010c, 0xfe000000);
        soc.Write(0x40e00118, 0xfe000000);
        soc.Write(0x40e00070, 4); // GAFR3_U is writable
        EXPECT_EQ(soc.Read(0x40e00070), 4u);
        soc.Write(0x40e00074, 0xffffffff); // adjacent reserved address is harmless
        EXPECT_EQ(soc.Read(0x40e00070), 4u);
    }

    TEST(Pxa270SocTest, SnapshotsWatchdogAndUnsupportedBlocksUseGuestSafePaths) {
        // A minimal synthetic ROM loops at the reset vector. This exercises the
        // real SoC wiring without distributing or requiring a Palm ROM image.
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * sizeof(uint32_t),
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };

        ASSERT_TRUE(soc.Save());
        const size_t emptyFrameSize = soc.GetSavestate().size;
        const uint8_t rgb[] = {255, 0, 0, 0, 0, 255, 0, 255, 0, 255, 255, 255,
                               20, 40, 60, 90, 120, 150, 200, 30, 70, 5, 15, 25};
        ASSERT_TRUE(soc.SetCameraImage(rgb, 4, 2, 12));
        write(0x50000004, 3u << 15);
        write(0x5000000c, 1);
        write(0x50000000, 0x100003ff);
        (void)read(0x50000028);
        write(0x58000000, 0x123456);
        ASSERT_TRUE(soc.Save()); // frame payload changes the cached layout
        Buffer buffer = soc.GetSavestate();
        EXPECT_GT(buffer.size, emptyFrameSize);
        std::vector<uint8_t> saved(buffer.size);
        std::memcpy(saved.data(), buffer.data, buffer.size);
        const uint32_t nextWord = read(0x50000028);
        write(0x58000000, 0);
        ASSERT_TRUE(soc.Load(saved.size(), saved.data()));
        EXPECT_EQ(read(0x58000000), 0x123456u & 0x00ff0fffu);
        EXPECT_EQ(read(0x50000028), nextWord);

        for (uint32_t address : {0x40800000u, 0x41400000u, 0x41600000u,
                                 0x41800000u, 0x4c000000u}) {
            uint32_t value = 0;
            EXPECT_FALSE(cpuMemOpExternal(cpu, &value, address, 4, false)) << std::hex << address;
        }
        uint32_t value = 0;
        EXPECT_FALSE(cpuMemOpExternal(cpu, &value, 0x40600300, 4, false));

        write(0x40f00030, 0x0f); // clear reset causes
        write(0x4090000c, 0x80007fffu); // locked trim survives a watchdog reset
        write(0x40a0000c, read(0x40a00010) + 3);
        write(0x40a00018, 1);     // watchdog enabled, interrupt remains masked
        EXPECT_EQ(soc.Run(100, 3250000), 100u);
        EXPECT_EQ(read(0x40f00030) & 0xf, 2u);
        EXPECT_EQ(read(0x40a00018), 0u);
        EXPECT_EQ(read(0x4090000c), 0x80007fffu);
        EXPECT_EQ(read(0x40900000), 0u);
        write(0x4090000c, 0);
        EXPECT_EQ(read(0x4090000c), 0x80007fffu);
    }

    TEST(Pxa270SocTest, Pxa255SnapshotAndTimerRemainCompatible) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        SocPXA soc(deviceTypeE2, 16u << 20, rom.data(), rom.size() * sizeof(uint32_t),
                   nullptr, 0, -1, 0);
        const Buffer nand = soc.GetNandData();
        ASSERT_EQ(nand.size, deviceConfigurationGetNandSize(deviceTypeE2));
        ASSERT_NE(nand.data, nullptr);
        EXPECT_EQ(static_cast<const uint8_t*>(nand.data)[0], 0xff);
        EXPECT_EQ(static_cast<const uint8_t*>(nand.data)[nand.size - 1], 0xff);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        write(0x40b00000, 0x11);
        write(0x40c00000, 0x22);
        write(0x40f00008, 0x12345678);
        ASSERT_TRUE(soc.Save());
        Buffer buffer = soc.GetSavestate();
        std::vector<uint8_t> saved(buffer.size);
        std::memcpy(saved.data(), buffer.data, buffer.size);
        write(0x40b00000, 0);
        write(0x40c00000, 0);
        write(0x40f00008, 0);
        ASSERT_TRUE(soc.Load(saved.size(), saved.data()));
        EXPECT_EQ(read(0x40b00000), 0x11u);
        EXPECT_EQ(read(0x40c00000), 0x22u);
        EXPECT_EQ(read(0x40f00008), 0x12345678u);
        const uint32_t before = read(0x40a00010);
        EXPECT_EQ(soc.Run(5000, 1000000000), 5000u);
        EXPECT_EQ(read(0x40a00010) - before, 18u);
    }

    TEST(Pxa270SocTest, PeriodicRtcMatchWakesWithAlarmInterruptDisabled) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * sizeof(uint32_t),
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        write(0x40f0000c, 1u << 31); // PWER.WERTC
        write(0x40900038, 2);        // 2 ms periodic match
        write(0x40900008, 0x8000);   // counter enabled, alarm interrupt disabled
        soc.Sleep();
        ASSERT_TRUE(soc.IsSleeping());
        EXPECT_EQ(soc.Run(7000, 3250000), 7000u);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(read(0x40900008) & 0x2000, 0u);
        EXPECT_EQ(read(0x40f00018) & (1u << 31), 1u << 31);
    }

    TEST(Pxa270SocTest, ZirePowerKeyWakesThroughTheKeypadMatrix) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        SocPXA soc(deviceTypeZire72, 16u << 20, rom.data(), rom.size() * sizeof(uint32_t),
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        write(0x40e0006c, (1u << 8) | (2u << 14));  // GPIO100 row 0, GPIO103 column 0
        write(0x40f00004, 0x20); // Enable GPIO receivers before reading power detect.
        write(0x40e0010c, 1u << 7);
        write(0x40f00050, 1u << 17); // PKWR GPIO100
        write(0x41500000, (1u << 12) | (1u << 13));
        EXPECT_TRUE(read(0x40e00000) & 1); // GPIO0 is power detect, not the key
        soc.Sleep();
        ASSERT_TRUE(soc.IsSleeping());
        soc.KeyDown(keyIdPower);
        EXPECT_EQ(soc.Run(150000, 3250000), 150000u);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_TRUE(read(0x40f00054) & (1u << 17));
        EXPECT_TRUE(read(0x40e00000) & 1);
    }

    TEST(Pxa270SocTest, PalmTxMatrixKeyDrivesConfiguredKeyboardWakeInput) {
        std::vector<uint32_t> rom(1024, 0xeafffffe);
        SocPXA soc(deviceTypeTX, 16u << 20, rom.data(), rom.size() * sizeof(uint32_t),
                   nullptr, 0, -1, 2);
        ArmCpu* cpu = soc.GetCpu();
        auto write = [&](uint32_t address, uint32_t value) {
            ASSERT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        auto read = [&](uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        // GPIO100 is matrix row 0 and GPIO104 is matrix column 1.
        write(0x40e0006c, (1u << 8) | (2u << 16));
        write(0x40e0010c, 1u << 8);
        write(0x40f00050, 1u << 17); // PKWR GPIO100
        const uint32_t keypad = (1u << 23) | (1u << 12);
        write(0x41500000, keypad | (1u << 14)); // enable and drive column 1
        soc.Sleep();
        ASSERT_TRUE(soc.IsSleeping());
        soc.KeyDown(keyIdHard1); // Palm TX row 0, column 1
        EXPECT_EQ(soc.Run(150000, 3250000), 150000u);
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(read(0x40f00054), 1u << 17);

        soc.KeyUp(keyIdHard1);
        EXPECT_EQ(soc.Run(150000, 3250000), 150000u);
        write(0x40f00054, 1u << 17);
        write(0x41500000, keypad); // no active column
        soc.Sleep();
        ASSERT_TRUE(soc.IsSleeping());
        soc.KeyDown(keyIdHard1);
        EXPECT_EQ(soc.Run(150000, 3250000), 150000u);
        EXPECT_TRUE(soc.IsSleeping());
        write(0x41500000, keypad | (1u << 14));
        EXPECT_FALSE(soc.IsSleeping());
        EXPECT_EQ(read(0x40f00054), 1u << 17);
    }
}  // namespace
