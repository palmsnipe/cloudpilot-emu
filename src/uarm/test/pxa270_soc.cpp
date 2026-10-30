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

        soc.Write(pwer, 2u << 16); // WEMUX2 selects GPIO38; both edges wake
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
