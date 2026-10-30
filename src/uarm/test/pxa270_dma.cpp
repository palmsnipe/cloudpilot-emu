#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "mem.h"
#include "pxa_DMA.h"
#include "pxa_AC97.h"
#include "pxa_IC.h"
#include "pxa_UART.h"
#include "pxa_SSP.h"
#include "pxa_I2S.h"
#include "pxa_MMC.h"
#include "pxa_TIMR.h"
#include "pxa_GPIO.h"
#include "pxa_RTC.h"
#include "pxa270_UDC.h"
#include "pxa270_IMC.h"
#include "pxa270_KPC.h"
#include "pxa270_CIF.h"
#include "savestate/savestateAll.h"

namespace {
    constexpr uint32_t kDma = 0x40000000;
    constexpr uint32_t RequestMap(uint32_t request) {
        return kDma + (request < 64 ? 0x100 + 4 * request : 0x1100 + 4 * (request - 64));
    }
    struct SspState {
        PxaSsp* ssp;
        template <typename T> void Save(T& state) { pxaSspSave(ssp, state, 0); }
        void Load(SavestateLoader<ChunkType>& state) { pxaSspLoad(ssp, state, 0); }
    };
    struct SspDmaState {
        PxaSsp* ssp;
        PxaDma* dma;
        template <typename T> void Save(T& state) {
            pxaSspSave(ssp, state);
            pxaDmaSave(dma, state);
        }
        void Load(SavestateLoader<ChunkType>& state) {
            pxaDmaLoad(dma, state);
            pxaSspLoad(ssp, state);
        }
    };
    struct OldSspState {
        template <typename T> void Save(T& state) {
            auto* chunk = state.GetChunk(ChunkType::pxaSsp, 0);
            SaveChunkHelper helper(*chunk);
            uint32_t cr0 = 0x8f, cr1 = 4, sr = 0x10;
            uint16_t rx[16] = {0xbeef}, tx[16] = {0xcafe};
            uint8_t rxUsed = 1, txUsed = 1;
            helper.Do32(cr0).Do32(cr1).Do32(sr).DoBuffer16(rx, 16).DoBuffer16(tx, 16)
                .Do(typename decltype(helper)::Pack8() << rxUsed << txUsed);
        }
    };
    struct TimerState {
        PxaTimr* timer;
        template <typename T> void Save(T& state) { pxaTimrSave(timer, state); }
        void Load(SavestateLoader<ChunkType>& state) { pxaTimrLoad(timer, state); }
    };
    struct DmaState {
        PxaDma* dma;
        template <typename T> void Save(T& state) { pxaDmaSave(dma, state); }
        void Load(SavestateLoader<ChunkType>& state) { pxaDmaLoad(dma, state); }
    };
    struct MmcDmaState {
        PxaMmc* mmc;
        PxaDma* dma;
        template <typename T> void Save(T& state) {
            pxaMmcSave(mmc, state);
            pxaDmaSave(dma, state);
        }
        void Load(SavestateLoader<ChunkType>& state) {
            pxaDmaLoad(dma, state);
            pxaMmcLoad(mmc, state);
        }
    };
    struct Ac97DmaState {
        PxaAC97* ac97;
        PxaDma* dma;
        template <typename T> void Save(T& state) {
            pxaAC97Save(ac97, state);
            pxaDmaSave(dma, state);
        }
        void Load(SavestateLoader<ChunkType>& state) {
            pxaDmaLoad(dma, state);
            pxaAC97Load(ac97, state);
        }
    };
    struct UartDmaState {
        PxaUart* uart;
        PxaDma* dma;
        template <typename T> void Save(T& state) {
            pxaUartSave(uart, state);
            pxaDmaSave(dma, state);
        }
        void Load(SavestateLoader<ChunkType>& state) {
            pxaDmaLoad(dma, state);
            pxaUartLoad(uart, state);
        }
    };
    struct LegacyUartState {
        template <typename T> void Save(T& state) {
            auto* chunk = state.GetChunk(ChunkType::pxaUart, 2);
            SaveChunkHelper helper(*chunk);
            uint16_t empty[64] = {}, received[64] = {0x55 | UART_CHAR_PAR_ERR};
            helper.Do(typename decltype(helper)::Pack8() << uint8_t{0xff} << uint8_t{0xff})
                .DoBuffer16(empty, 64)
                .Do(typename decltype(helper)::Pack8() << uint8_t{0} << uint8_t{1})
                .DoBuffer16(received, 64)
                .Do(typename decltype(helper)::Pack16() << uint16_t{0} << uint16_t{0})
                .Do16(0)
                .Do(typename decltype(helper)::Pack8() << uint8_t{PXA_I_FFUART} << uint8_t{0}
                    << uint8_t{0x44} << uint8_t{0xc6})
                .Do(typename decltype(helper)::Pack8() << uint8_t{0x41} << uint8_t{0}
                    << uint8_t{0xe5} << uint8_t{8})
                .Do(typename decltype(helper)::Pack8() << uint8_t{0x10} << uint8_t{0}
                    << uint8_t{0x0c} << uint8_t{0})
                .Do8(0)
                .Do(typename decltype(helper)::BoolPack() << false << false << false)
                .Do32(0);
        }
    };
    struct UartClient {
        uint_fast16_t next = UART_CHAR_NONE;
        std::vector<uint8_t> sent;
        static uint_fast16_t Read(void* data) {
            auto* self = static_cast<UartClient*>(data);
            const auto result = self->next;
            self->next = UART_CHAR_NONE;
            return result;
        }
        static void Write(uint_fast16_t value, void* data) {
            static_cast<UartClient*>(data)->sent.push_back(value);
        }
    };
    struct Pxa270PeripheralState {
        PxaImc* imc;
        PxaKpc* keypad;
        Pxa270Udc* usb;
        template <typename T> void Save(T& state) {
            pxaImcSave(imc, state);
            pxaKpcSave(keypad, state);
            pxa270UdcSave(usb, state);
        }
        void Load(SavestateLoader<ChunkType>& loader) {
            pxaImcLoad(imc, loader);
            pxaKpcLoad(keypad, loader);
            pxa270UdcLoad(usb, loader);
        }
    };
    struct EmptyState { template <typename T> void Save(T&) {} };
    struct CameraState {
        PxaCif* camera;
        template <typename T> void Save(T& state) { pxaCifSave(camera, state); }
        void Load(SavestateLoader<ChunkType>& loader) { pxaCifLoad(camera, loader); }
    };
    struct RtcState {
        PxaRtc* rtc;
        template <typename T> void Save(T& state) { pxaRtcSave(rtc, state); }
        void Load(SavestateLoader<ChunkType>& loader) { pxaRtcLoad(rtc, loader); }
    };
    struct I2sState {
        PxaI2s* i2s;
        template <typename T> void Save(T& state) { pxaI2sSave(i2s, state); }
        void Load(SavestateLoader<ChunkType>& loader) { pxaI2sLoad(i2s, loader); }
    };

    class PxaDmaTest : public ::testing::Test {
       protected:
        std::vector<uint8_t> bytes = std::vector<uint8_t>(65536);
        ArmMem* mem = memInit();
        PxaIc* ic = nullptr;
        PxaDma* dma = nullptr;
        unsigned memoryAccesses = 0;

        static bool Access(void* data, uint32_t address, uint_fast8_t size, bool write,
                           void* buffer) {
            auto* self = static_cast<PxaDmaTest*>(data);
            ++self->memoryAccesses;
            if (static_cast<uint64_t>(address) + size > self->bytes.size()) return false;
            if (write)
                std::memcpy(self->bytes.data() + address, buffer, size);
            else
                std::memcpy(buffer, self->bytes.data() + address, size);
            return true;
        }

        static void Reschedule(void*, uint32_t) {}

        void SetUp() override {
            ASSERT_TRUE(memRegionAdd(mem, 0, bytes.size(), Access, this));
            // With all interrupts masked, this controller does not need a CPU or SoC.
            ic = pxaIcInit(nullptr, mem, nullptr, 0);
            Write(0x40d00014, 1);  // Masked interrupts cannot wake the absent SoC.
            dma = pxaDmaInit(mem, {Reschedule, nullptr}, ic);
        }

        void TearDown() override {
            std::free(dma);
            std::free(ic);
            std::free(mem);
        }

        void Write(uint32_t address, uint32_t value) {
            ASSERT_TRUE(memAccess(mem, address, 4, true, &value));
        }

        uint32_t Read(uint32_t address) {
            uint32_t value = 0;
            EXPECT_TRUE(memAccess(mem, address, 4, false, &value));
            return value;
        }

        void StartNoDescriptor(uint32_t source, uint32_t target, uint32_t command) {
            Write(kDma, 0x40000000);  // NODESCFETCH
            Write(kDma + 0x204, source);
            Write(kDma + 0x208, target);
            Write(kDma + 0x20c, command);
            Write(kDma, 0xc0000000);  // RUN | NODESCFETCH
        }
    };

    TEST_F(PxaDmaTest, MemoryToMemoryCopiesAlignedAndUnalignedTrailingBytes) {
        for (unsigned size : {1u, 4u, 7u, 17u, 65u}) {
            SCOPED_TRACE(size);
            std::fill(bytes.begin() + 0x1000, bytes.begin() + 0x1100, 0);
            std::fill(bytes.begin() + 0x2000, bytes.begin() + 0x2100, 0);
            for (unsigned i = 0; i < size; ++i) bytes[0x1001 + i] = i + 1;
            Write(kDma + 0xa0, 1);  // DALGN channel 0
            StartNoDescriptor(0x1001, 0x2003, 0xc0010000 | size);
            pxaDmaPeriodic(dma);
            EXPECT_EQ(std::memcmp(bytes.data() + 0x1001, bytes.data() + 0x2003, size), 0);
            EXPECT_EQ(Read(kDma) & 0x80000009, 0x00000008u);  // stopped, no bus error
        }
    }

    TEST_F(PxaDmaTest, BusFaultStopsAChannelWithoutHanging) {
        StartNoDescriptor(0x1000, 0x20000, 0xc0010004);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(kDma) & 0x80000009, 0x00000009u);
        EXPECT_FALSE(pxaDmaTaskRequired(dma));
    }

    TEST_F(PxaDmaTest, MisalignedPeripheralTransferSignalsBusError) {
        StartNoDescriptor(0x1000, 0x2000, 0xc001c003);  // word width, length 3
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(kDma) & 0x80000009, 0x00000009u);
    }

    TEST_F(PxaDmaTest, CircularDescriptorChainReturnsToScheduler) {
        const uint32_t descriptor[] = {0x1000, 0x2000, 0x3000, 0xc0010004};
        std::memcpy(bytes.data() + 0x1000, descriptor, sizeof(descriptor));
        bytes[0x2000] = 0x5a;
        Write(kDma + 0x200, 0x1000);
        Write(kDma, 0x80000000);
        memoryAccesses = 0;
        pxaDmaPeriodic(dma);
        EXPECT_EQ(bytes[0x3000], 0x5a);
        EXPECT_TRUE(pxaDmaTaskRequired(dma));
        EXPECT_LT(memoryAccesses, 4096u);
    }

    TEST_F(PxaDmaTest, CompareDescriptorBranchesOnTheFullImmediateValue) {
        const uint32_t compare[] = {0x1102, 0x2000, 3, 0x02801fff};
        const uint32_t noMatch[] = {1, 0x3000, 0x4000, 0xc0010004};
        const uint32_t match[] = {1, 0x3010, 0x4010, 0xc0010004};
        std::memcpy(bytes.data() + 0x1000, compare, sizeof(compare));
        std::memcpy(bytes.data() + 0x1100, noMatch, sizeof(noMatch));
        std::memcpy(bytes.data() + 0x1120, match, sizeof(match));
        bytes[0x3000] = 0x11;
        bytes[0x3010] = 0x22;
        for (uint32_t source : {3u, 4u}) {
            SCOPED_TRACE(source);
            std::memcpy(bytes.data() + 0x2000, &source, sizeof(source));
            bytes[0x4000] = bytes[0x4010] = 0;
            Write(kDma, 0);
            Write(kDma + 0x200, 0x1000);
            Write(kDma, 0x80000000);
            pxaDmaPeriodic(dma);
            EXPECT_EQ(Read(kDma) & 0x400, source == 3 ? 0x400u : 0u);
            EXPECT_EQ(bytes[0x4000], source == 3 ? 0 : 0x11);
            EXPECT_EQ(bytes[0x4010], source == 3 ? 0x22 : 0);
            EXPECT_EQ(Read(kDma) & 0x80000009, 8u);
        }
    }

    TEST_F(PxaDmaTest, CompareDescriptorFetchesBothAddressesAndFaultsSafely) {
        const uint32_t compare[] = {1, 0x2000, 0x2010, 0x02000000};
        std::memcpy(bytes.data() + 0x1000, compare, sizeof(compare));
        const uint32_t value = 0x55667788;
        std::memcpy(bytes.data() + 0x2000, &value, sizeof(value));
        std::memcpy(bytes.data() + 0x2010, &value, sizeof(value));
        Write(kDma + 0x200, 0x1000);
        Write(kDma, 0x80000000);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(kDma) & 0x409, 0x408u);

        const uint32_t invalid = 0x20000;
        std::memcpy(bytes.data() + 0x1004, &invalid, sizeof(invalid));
        Write(kDma, 0);
        Write(kDma + 0x200, 0x1000);
        Write(kDma, 0x80000000);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(kDma) & 0x80000009, 9u);
    }

    TEST_F(PxaDmaTest, DpcsrAndAlignmentRegistersAreIndependent) {
        EXPECT_EQ(Read(kDma + 0xa4), 0x80000000u);
        Write(kDma + 0xa0, 0x1234);
        Write(kDma + 0xa4, 0);
        EXPECT_EQ(Read(kDma + 0xa0), 0x1234u);
        EXPECT_EQ(Read(kDma + 0xa4), 0u);
        Write(kDma + 0xa4, 0xffffffff);
        EXPECT_EQ(Read(kDma + 0xa4), 0x80000000u);
    }

    TEST_F(PxaDmaTest, SnapshotRetainsRequestLinesWhenTheyAreRemapped) {
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x82);
        pxaDmaExternalReq(dma, DMA_CMR_FFUART_RX, true);
        DmaState target{dma};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        pxaDmaExternalReq(dma, DMA_CMR_FFUART_RX, false);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x83);
        EXPECT_FALSE(Read(kDma + 8) & 0x100);
        EXPECT_TRUE(Read(kDma + 12) & 0x100);
    }

    TEST_F(PxaDmaTest, MmcDeassertsDmaRequestsWhenDmaIsDisabled) {
        constexpr uint32_t mmcBase = 0x41100000;
        auto* mmc = pxaMmcInit(mem, ic, dma, true);
        Write(RequestMap(DMA_CMR_MMC_RX), 0x80);
        Write(RequestMap(DMA_CMR_MMC_TX), 0x81);
        Write(mmcBase + 0x20, 1);       // one block

        Write(mmcBase + 0x10, 0x84);   // receive data with DMA enabled
        EXPECT_TRUE(Read(kDma) & 0x100);
        EXPECT_FALSE(Read(kDma + 4) & 0x100);
        Write(mmcBase + 0x10, 0x04);   // receive data with DMA disabled
        EXPECT_FALSE(Read(kDma) & 0x100);

        Write(mmcBase + 0x10, 0x8c);   // transmit data with DMA enabled
        EXPECT_FALSE(Read(kDma) & 0x100);
        EXPECT_TRUE(Read(kDma + 4) & 0x100);
        Write(mmcBase + 0x10, 0x0c);   // transmit data with DMA disabled
        EXPECT_FALSE(Read(kDma + 4) & 0x100);

        // Older snapshots can contain a stale asserted DMA line alongside
        // a controller configuration with DMA disabled.
        pxaDmaExternalReq(dma, DMA_CMR_MMC_TX, true);
        MmcDmaState target{mmc, dma};
        Savestate<ChunkType> snapshot;
        ASSERT_TRUE(snapshot.Save(target));
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(snapshot.GetBuffer(), snapshot.GetSize(), target));
        EXPECT_FALSE(Read(kDma + 4) & 0x100);
        std::free(mmc);
    }

    TEST_F(PxaDmaTest, Ac97DmaDisableGatesAllFiveRequestsAndSurvivesRestore) {
        constexpr uint32_t ac = 0x40500000;
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        const uint32_t requests[] = {DMA_CMR_AC97_AUDIO_RX, DMA_CMR_AC97_MIC,
                                    DMA_CMR_AC97_MODEM_RX, DMA_CMR_AC97_AUDIO_TX,
                                    DMA_CMR_AC97_MODEM_TX};
        for (unsigned i = 0; i < 5; ++i) Write(RequestMap(requests[i]), 0x80 | i);
        Write(ac + 0x0c, 2);  // nCRST=1, nDMAEN=0
        for (const auto codec : {Ac97PrimaryAudio, Ac97SecondaryAudio, Ac97PrimaryModem})
            for (unsigned i = 0; i < 8; ++i) pxaAC97clientClientHaveData(ac97, codec, i + 1);
        for (unsigned i = 0; i < 5; ++i) EXPECT_TRUE(Read(kDma + 4 * i) & 0x100);
        Write(ac + 0x0c, 0x01000002);  // nDMAEN disables requests, not FSR status
        EXPECT_EQ(Read(ac + 0x0c), 0x01000002u);
        for (unsigned i = 0; i < 5; ++i) EXPECT_FALSE(Read(kDma + 4 * i) & 0x100);
        for (uint32_t status : {0x10u, 0x14u, 0x18u, 0x110u, 0x118u})
            EXPECT_TRUE(Read(ac + status) & 4);
        // A disabled controller must also repair stale request levels from an older snapshot.
        for (auto request : requests) pxaDmaExternalReq(dma, request, true);
        Ac97DmaState target{ac97, dma};
        Savestate<ChunkType> snapshot;
        ASSERT_TRUE(snapshot.Save(target));
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(snapshot.GetBuffer(), snapshot.GetSize(), target));
        for (unsigned i = 0; i < 5; ++i) EXPECT_FALSE(Read(kDma + 4 * i) & 0x100);
        Write(ac + 0x0c, 2);
        for (unsigned i = 0; i < 5; ++i) EXPECT_TRUE(Read(kDma + 4 * i) & 0x100);
        // Conversely, repair missing levels from an enabled controller's snapshot.
        for (auto request : requests) pxaDmaExternalReq(dma, request, false);
        ASSERT_TRUE(snapshot.Save(target));
        ASSERT_TRUE(loader.Load(snapshot.GetBuffer(), snapshot.GetSize(), target));
        for (unsigned i = 0; i < 5; ++i) EXPECT_TRUE(Read(kDma + 4 * i) & 0x100);
        std::free(ac97);
    }

    TEST_F(PxaDmaTest, Ac97ReceiveEndOfChainSignalsTailDataAndRequiresDedicatedClear) {
        constexpr uint32_t ac = 0x40500000;
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        Write(ac + 0x0c, 2);
        const struct { Ac97Codec codec; uint32_t request, data, status, summary; } ports[] = {
            {Ac97PrimaryAudio, DMA_CMR_AC97_AUDIO_RX, 0x40, 0x14, 0x20},
            {Ac97SecondaryAudio, DMA_CMR_AC97_MIC, 0x60, 0x18, 0x80},
            {Ac97PrimaryModem, DMA_CMR_AC97_MODEM_RX, 0x140, 0x118, 0x02},
        };
        for (const auto& port : ports) {
            SCOPED_TRACE(port.request);
            Write(RequestMap(port.request), 0x80);
            for (unsigned i = 0; i < 10; ++i) pxaAC97clientClientHaveData(ac97, port.codec, i + 1);
            StartNoDescriptor(ac + port.data, 0x2000, 0x6003c020); // eight words, source flow
            pxaDmaPeriodic(dma);
            EXPECT_EQ(Read(kDma) & 0x80000009u, 8u);
            for (unsigned i = 0; i < 8; ++i) EXPECT_EQ(Read(0x2000 + 4 * i), i + 1);
            EXPECT_EQ(Read(ac + port.status) & 0x1cu, 8u);  // two-word tail, below FSR
            EXPECT_TRUE(Read(ac + 0x1c) & port.summary);
            EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_AC97)); // no FIFO IRQ enable needed
            EXPECT_EQ(Read(ac + port.data), 9u);
            EXPECT_EQ(Read(ac + port.data), 10u);
            EXPECT_EQ(Read(ac + port.data), 0u);  // empty read latches FIFOE
            Write(ac + port.status, 0x18);        // simultaneous clear must leave EOC set
            EXPECT_EQ(Read(ac + port.status) & 0x18u, 8u);
            Write(ac + port.status, 8);           // dedicated EOC clear
            EXPECT_EQ(Read(ac + port.status) & 8u, 0u);
            EXPECT_FALSE(Read(ac + 0x1c) & port.summary);
            EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_AC97));
            Write(RequestMap(port.request), 0);
        }
        std::free(ac97);
    }

    TEST_F(PxaDmaTest, Ac97ReceiveEndOfChainSuppressesEmptyFifoInterrupt) {
        constexpr uint32_t ac = 0x40500000;
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        Write(ac + 0x0c, 2);
        Write(RequestMap(DMA_CMR_AC97_AUDIO_RX), 0x80);
        for (unsigned i = 0; i < 8; ++i) pxaAC97clientClientHaveData(ac97, Ac97PrimaryAudio, i);
        StartNoDescriptor(ac + 0x40, 0x2000, 0x6003c020);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(ac + 0x14) & 8u, 0u);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_AC97));
        std::free(ac97);
    }

    TEST_F(PxaDmaTest, Ac97DescriptorChainRestoresAndSignalsOnlyItsFinalTail) {
        constexpr uint32_t ac = 0x40500000;
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        Write(ac + 0x0c, 2);
        Write(RequestMap(DMA_CMR_AC97_AUDIO_RX), 0x80);
        Write(0x1000, 0x1100);
        Write(0x1004, ac + 0x40);
        Write(0x1008, 0x2000);
        Write(0x100c, 0x6003c020);
        Write(0x1100, 1);  // end of chain
        Write(0x1104, ac + 0x40);
        Write(0x1108, 0x2020);
        Write(0x110c, 0x6003c020);
        for (unsigned i = 0; i < 16; ++i)
            pxaAC97clientClientHaveData(ac97, Ac97PrimaryAudio, i + 1);
        Write(kDma + 0x200, 0x1000);
        Write(kDma, 0x80000000);
        pxaDmaPeriodic(dma);
        EXPECT_FALSE(Read(ac + 0x14) & 8); // a descriptor boundary is not EOC
        for (unsigned i = 16; i < 18; ++i)
            pxaAC97clientClientHaveData(ac97, Ac97PrimaryAudio, i + 1);
        Ac97DmaState target{ac97, dma};
        Savestate<ChunkType> snapshot;
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(snapshot.Save(target));
        pxaDmaPeriodic(dma);
        EXPECT_TRUE(Read(ac + 0x14) & 8);
        ASSERT_TRUE(loader.Load(snapshot.GetBuffer(), snapshot.GetSize(), target));
        EXPECT_FALSE(Read(ac + 0x14) & 8);
        pxaDmaPeriodic(dma);
        for (unsigned i = 0; i < 16; ++i) EXPECT_EQ(Read(0x2000 + 4 * i), i + 1);
        EXPECT_EQ(Read(ac + 0x14) & 0x1cu, 8u);
        ASSERT_TRUE(snapshot.Save(target)); // EOC and interrupt survive restoration too
        EXPECT_EQ(Read(ac + 0x40), 17u);
        EXPECT_EQ(Read(ac + 0x40), 18u);
        Write(ac + 0x14, 8);
        ASSERT_TRUE(loader.Load(snapshot.GetBuffer(), snapshot.GetSize(), target));
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_AC97));
        EXPECT_EQ(Read(ac + 0x40), 17u);
        EXPECT_EQ(Read(ac + 0x40), 18u);
        Write(ac + 0x14, 8);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_AC97));
        std::free(ac97);
    }

    TEST_F(PxaDmaTest, Ac97TransmitWaitsForEnableAndConsumesWordBursts) {
        constexpr uint32_t ac = 0x40500000;
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        Write(RequestMap(DMA_CMR_AC97_AUDIO_TX), 0x80);
        for (unsigned i = 0; i < 8; ++i) Write(0x2000 + 4 * i, i + 1);
        Write(ac + 0x0c, 0x01000002);
        StartNoDescriptor(0x2000, ac + 0x40, 0x9003c020);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(kDma + 0x20c) & 0x1fffu, 32u);
        Write(ac + 0x0c, 2);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(kDma) & 0x80000009u, 8u);
        EXPECT_FALSE(Read(kDma) & 0x100);
        for (unsigned i = 0; i < 8; ++i) {
            uint32_t sample = 0;
            ASSERT_TRUE(pxaAC97clientClientWantData(ac97, Ac97PrimaryAudio, &sample));
            EXPECT_EQ(sample, i + 1);
        }
        EXPECT_TRUE(Read(kDma) & 0x100);
        std::free(ac97);
    }

    TEST_F(PxaDmaTest, Ac97HalfwordReadDoesNotOverwriteTheHostBuffer) {
        auto* ac97 = pxaAC97Init(mem, ic, dma);
        for (const auto port : {std::pair{Ac97PrimaryAudio, 0x40u},
                                std::pair{Ac97SecondaryAudio, 0x60u},
                                std::pair{Ac97PrimaryModem, 0x140u}}) {
            pxaAC97clientClientHaveData(ac97, port.first, 0xaabb1234);
            uint16_t buffer[2] = {0, 0x5678};
            ASSERT_TRUE(memAccess(mem, 0x40500000 + port.second, 2, false, buffer));
            EXPECT_EQ(buffer[0], 0x1234u);
            EXPECT_EQ(buffer[1], 0x5678u);
        }
        std::free(ac97);
    }

    TEST_F(PxaDmaTest, UartRequestsFollowFifoLevelsAndMappings) {
        struct Source {
            uint_fast16_t next = UART_CHAR_NONE;
            static uint_fast16_t Read(void* data) {
                auto* self = static_cast<Source*>(data);
                const auto result = self->next;
                self->next = UART_CHAR_NONE;
                return result;
            }
        } source;

        struct Port { uint32_t base; uint8_t rx; uint8_t irq; };
        for (const auto port : {Port{PXA_FFUART_BASE, DMA_CMR_FFUART_RX, PXA_I_FFUART},
                                Port{PXA_BTUART_BASE, DMA_CMR_BTUART_RX, PXA_I_BTUART},
                                Port{PXA_STUART_BASE, DMA_CMR_STUART_RX, PXA_I_STUART}}) {
            SCOPED_TRACE(port.base);
            auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, port.base, port.irq, port.rx);
            pxaUartSetFuncs(uart, Source::Read, nullptr, nullptr, nullptr, &source);
            Write(port.base + 8, 0x41);   // FIFO on; RX threshold 8
            Write(port.base + 4, 0xc0);   // UART and DMA enabled
            Write(RequestMap(port.rx), 0x82);
            Write(RequestMap(port.rx + 1), 0x83);
            EXPECT_FALSE(Read(kDma + 4 * 2) & 0x100);
            EXPECT_TRUE(Read(kDma + 4 * 3) & 0x100); // mapping after assertion

            for (unsigned i = 0; i < 8; ++i) {
                source.next = i + 1;
                pxaUartProcess(uart);
            }
            EXPECT_TRUE(Read(kDma + 4 * 2) & 0x100);
            EXPECT_EQ(Read(port.base), 1u);
            EXPECT_FALSE(Read(kDma + 4 * 2) & 0x100);
            source.next = 0x55 | UART_CHAR_PAR_ERR;
            pxaUartProcess(uart);
            EXPECT_FALSE(Read(kDma + 4 * 2) & 0x100); // error inhibits receive DMA
            for (unsigned i = 0; i < 8; ++i) (void)Read(port.base);
            EXPECT_FALSE(Read(kDma + 4 * 2) & 0x100);

            // Thirty-two queued bytes (plus one in the shift register) stop TX requests.
            for (unsigned i = 0; i < 33; ++i) Write(port.base, i);
            EXPECT_FALSE(Read(kDma + 4 * 3) & 0x100);
            pxaUartProcess(uart);
            EXPECT_TRUE(Read(kDma + 4 * 3) & 0x100);
            Write(port.base + 4, 0x40);
            EXPECT_FALSE(Read(kDma + 4 * 3) & 0x100);
            Write(RequestMap(port.rx), 0);
            Write(RequestMap(port.rx + 1), 0);
            std::free(uart);
        }
    }

    TEST_F(PxaDmaTest, UartDmaFifoErrorsInterruptWithoutLineStatusEnableAndSurviveRestore) {
        struct Port { uint32_t base; uint8_t rx; uint8_t irq; };
        for (const auto port : {Port{PXA_FFUART_BASE, DMA_CMR_FFUART_RX, PXA_I_FFUART},
                                Port{PXA_BTUART_BASE, DMA_CMR_BTUART_RX, PXA_I_BTUART},
                                Port{PXA_STUART_BASE, DMA_CMR_STUART_RX, PXA_I_STUART}}) {
            SCOPED_TRACE(port.base);
            UartClient client;
            auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, port.base,
                                     port.irq, port.rx);
            pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
            Write(RequestMap(port.rx), 0x82);
            Write(RequestMap(port.rx + 1), 0x83);
            Write(port.base + 0x10, 8);  // Route UART interrupts to the interrupt controller.
            for (const auto error : {UART_CHAR_PAR_ERR, UART_CHAR_FRAME_ERR, UART_CHAR_BREAK}) {
                SCOPED_TRACE(error);
                Write(port.base + 8, 0x43);  // Reset RX; FIFO enabled, threshold 8.
                Write(port.base + 4, 0x40);  // Unit enabled, all interrupts and DMA disabled.
                for (unsigned i = 0; i < 8; ++i) {
                    client.next = i + 1;
                    if (i == 7) client.next |= error;
                    pxaUartProcess(uart);
                }
                // FIFOE reports errors anywhere in the FIFO, independently of IER.
                // The front character is still good, so its individual error bits are clear.
                EXPECT_EQ(Read(port.base + 0x14) & 0x9c, 0x80u);
                EXPECT_TRUE(Read(port.base + 8) & 1);
                EXPECT_FALSE(Read(0x40d00010) & (1u << port.irq));

                Write(port.base + 4, 0xc0);  // DMA enabled, RLSE still disabled.
                EXPECT_EQ(Read(port.base + 8) & 0x0f, 6u);
                EXPECT_TRUE(Read(0x40d00010) & (1u << port.irq));
                EXPECT_FALSE(Read(kDma + 8) & 0x100);  // RX stalls until PIO removes the error.
                EXPECT_TRUE(Read(kDma + 12) & 0x100);  // TX requests are independent.
                Write(port.base + 4, 0x40);
                EXPECT_TRUE(Read(port.base + 8) & 1);
                Write(port.base + 4, 0xc0);

                UartDmaState target{uart, dma};
                Savestate<ChunkType> state;
                ASSERT_TRUE(state.Save(target));
                Write(port.base + 8, 0x43);
                EXPECT_FALSE(Read(port.base + 0x14) & 0x80);
                EXPECT_FALSE(Read(0x40d00010) & (1u << port.irq));
                SavestateLoader<ChunkType> loader;
                ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
                EXPECT_EQ(Read(port.base + 8) & 0x0f, 6u);
                EXPECT_TRUE(Read(0x40d00010) & (1u << port.irq));
                EXPECT_FALSE(Read(kDma + 8) & 0x100);
                for (unsigned i = 0; i < 7; ++i) EXPECT_EQ(Read(port.base), i + 1);
                EXPECT_TRUE(Read(port.base + 0x14) & 0x80);  // LSR reads do not clear FIFOE.
                EXPECT_EQ(Read(port.base + 8) & 0x0f, 6u); // DMA error survives LSR acknowledgement.
                EXPECT_FALSE(Read(kDma + 8) & 0x100);
                (void)Read(port.base);
                EXPECT_FALSE(Read(port.base + 0x14) & 0x80);
                EXPECT_TRUE(Read(port.base + 8) & 1);
                EXPECT_FALSE(Read(0x40d00010) & (1u << port.irq));
                for (unsigned i = 0; i < 8; ++i) {
                    client.next = i + 1;
                    pxaUartProcess(uart);
                }
                EXPECT_TRUE(Read(kDma + 8) & 0x100);  // Clean receive DMA resumes automatically.
            }
            Write(RequestMap(port.rx), 0);
            Write(RequestMap(port.rx + 1), 0);
            std::free(uart);
        }
    }

    TEST_F(PxaDmaTest, UartLineErrorsWaitForTheFifoHeadAndAcknowledgeOnceAcrossRestore) {
        struct Port { uint32_t base; uint8_t rx; uint8_t irq; };
        for (const auto port : {Port{PXA_FFUART_BASE, DMA_CMR_FFUART_RX, PXA_I_FFUART},
                                Port{PXA_BTUART_BASE, DMA_CMR_BTUART_RX, PXA_I_BTUART},
                                Port{PXA_STUART_BASE, DMA_CMR_STUART_RX, PXA_I_STUART}}) {
            SCOPED_TRACE(port.base);
            UartClient client;
            auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, port.base,
                                     port.irq, port.rx);
            pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
            Write(port.base + 0x10, 8);
            for (const auto error : {UART_CHAR_PAR_ERR, UART_CHAR_FRAME_ERR, UART_CHAR_BREAK}) {
                SCOPED_TRACE(error);
                Write(port.base + 8, 0x43); // FIFO, threshold 8, reset RX.
                Write(port.base + 4, 0x44); // RLSE enabled, DMA disabled.
                for (unsigned i = 0; i < 3; ++i) {
                    client.next = 0x30 + i;
                    if (i) client.next |= error;
                    pxaUartProcess(uart);
                }
                EXPECT_EQ(Read(port.base + 0x14) & 0x9e, 0x80u);
                EXPECT_TRUE(Read(port.base + 8) & 1); // Bad characters behind a good head.
                EXPECT_FALSE(Read(0x40d00010) & (1u << port.irq));
                EXPECT_EQ(Read(port.base), 0x30u);
                EXPECT_EQ(Read(port.base + 8) & 0x0f, 6u);
                EXPECT_TRUE(Read(0x40d00010) & (1u << port.irq));

                UartDmaState target{uart, dma};
                Savestate<ChunkType> pending;
                ASSERT_TRUE(pending.Save(target));
                const uint32_t statusBit = error == UART_CHAR_PAR_ERR ? 4 :
                                           error == UART_CHAR_FRAME_ERR ? 8 : 16;
                EXPECT_EQ(Read(port.base + 0x14) & 0x9e, 0x80u | statusBit);
                EXPECT_EQ(Read(port.base + 0x14) & 0x9e, 0x80u); // Acknowledge, retain FIFOE.
                EXPECT_TRUE(Read(port.base + 8) & 1);
                SavestateLoader<ChunkType> pendingLoader;
                ASSERT_TRUE(pendingLoader.Load(pending.GetBuffer(), pending.GetSize(), target));
                EXPECT_EQ(Read(port.base + 8) & 0x0f, 6u);
                EXPECT_EQ(Read(port.base + 0x14) & 0x9e, 0x80u | statusBit);

                Savestate<ChunkType> acknowledged;
                ASSERT_TRUE(acknowledged.Save(target));
                Write(port.base + 8, 0x43);
                SavestateLoader<ChunkType> acknowledgedLoader;
                ASSERT_TRUE(acknowledgedLoader.Load(acknowledged.GetBuffer(), acknowledged.GetSize(), target));
                pxaUartProcess(uart);
                Write(port.base + 4, 0x40);
                Write(port.base + 4, 0x44);
                EXPECT_EQ(Read(port.base + 0x14) & 0x9e, 0x80u);
                EXPECT_TRUE(Read(port.base + 8) & 1); // Same head must not report twice.
                EXPECT_FALSE(Read(0x40d00010) & (1u << port.irq));
                (void)Read(port.base);
                EXPECT_EQ(Read(port.base + 8) & 0x0f, 6u); // Next bad character reports anew.
                EXPECT_EQ(Read(port.base + 0x14) & 0x9e, 0x80u | statusBit);
                (void)Read(port.base);
                EXPECT_EQ(Read(port.base + 0x14) & 0x9e, 0u);
                EXPECT_TRUE(Read(port.base + 8) & 1);
            }
            std::free(uart);
        }
    }

    TEST_F(PxaDmaTest, UartOverrunAcknowledgesWithoutDiscardingBufferedData) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(PXA_FFUART_BASE + 0x10, 8);
        for (bool fifo : {false, true}) {
            SCOPED_TRACE(fifo);
            Write(PXA_FFUART_BASE + 8, fifo ? 0x43 : 0);
            Write(PXA_FFUART_BASE + 4, 0x45); // RLSE and received-data interrupts.
            const unsigned capacity = fifo ? 64 : 1;
            for (unsigned i = 0; i <= capacity; ++i) {
                client.next = i + 1;
                pxaUartProcess(uart);
            }
            EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 6u); // Overrun has priority.
            EXPECT_EQ(Read(PXA_FFUART_BASE + 0x14) & 0x9e, 2u);
            EXPECT_EQ(Read(PXA_FFUART_BASE + 0x14) & 0x9e, 0u);
            EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 4u); // Data remains pending.
            for (unsigned i = 0; i < capacity; ++i) EXPECT_EQ(Read(PXA_FFUART_BASE), i + 1);
            EXPECT_FALSE(Read(PXA_FFUART_BASE + 0x14) & 1);
            EXPECT_TRUE(Read(PXA_FFUART_BASE + 8) & 1);
        }
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartNonFifoLineErrorsRemainLatchedUntilLsrIsRead) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(PXA_FFUART_BASE + 0x10, 8);
        Write(PXA_FFUART_BASE + 4, 0x45);
        client.next = 0x55 | UART_CHAR_PAR_ERR | UART_CHAR_FRAME_ERR;
        pxaUartProcess(uart);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 6u);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 0x14) & 0x9e, 0xcu);
        pxaUartProcess(uart);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 0x14) & 0x9e, 0u);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 4u);
        EXPECT_EQ(Read(PXA_FFUART_BASE), 0x55u);
        client.next = 0x66 | UART_CHAR_PAR_ERR;
        pxaUartProcess(uart);
        // Reading data is not an acknowledgement of the sticky line-status bits.
        EXPECT_EQ(Read(PXA_FFUART_BASE), 0x66u);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 6u);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 0x14) & 0x9e, 4u);
        EXPECT_TRUE(Read(PXA_FFUART_BASE + 8) & 1);
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartLegacySnapshotLineErrorCanBeAcknowledged) {
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        LegacyUartState legacy;
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(legacy));
        SavestateLoader<ChunkType> loader;
        // This fixture intentionally has no DMA chunk; load the UART alone.
        struct Target {
            PxaUart* uart;
            void Load(SavestateLoader<ChunkType>& loader) { pxaUartLoad(uart, loader); }
        } uartTarget{uart};
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), uartTarget));
        EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 6u);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 0x14) & 0x9e, 0x84u);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 0x14) & 0x9e, 0x80u);
        EXPECT_TRUE(Read(PXA_FFUART_BASE + 8) & 1);
        EXPECT_EQ(Read(PXA_FFUART_BASE), 0x55u);
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartSupportsPackedBusAndReceiveTrailingRequest) {
        struct Source {
            uint_fast16_t next = UART_CHAR_NONE;
            static uint_fast16_t Read(void* data) {
                auto* self = static_cast<Source*>(data);
                const auto result = self->next;
                self->next = UART_CHAR_NONE;
                return result;
            }
        } source;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, Source::Read, nullptr, nullptr, nullptr, &source);
        Write(kDma + 0x100 + 4 * DMA_CMR_FFUART_RX, 0x82);
        Write(PXA_FFUART_BASE + 8, 0x71);  // threshold 8, BUS=32, trailing enabled
        Write(PXA_FFUART_BASE + 4, 0xc0);
        for (unsigned i = 0; i < 4; ++i) {
            source.next = 0x11 * (i + 1);
            pxaUartProcess(uart);
        }
        EXPECT_FALSE(Read(kDma + 8) & 0x100);
        for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
        EXPECT_TRUE(Read(kDma + 8) & 0x100);
        EXPECT_EQ(Read(PXA_FFUART_BASE), 0x44332211u);
        EXPECT_FALSE(Read(kDma + 8) & 0x100);
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartDmaTrailingBytesPreserveMemoryAndRaiseEor) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, UartClient::Write, nullptr, nullptr, &client);
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x80);
        Write(PXA_FFUART_BASE + 8, 0x71);
        Write(PXA_FFUART_BASE + 4, 0xc0);

        for (unsigned count : {1u, 2u, 3u}) {
            SCOPED_TRACE(count);
            std::fill(bytes.begin() + 0x2000, bytes.begin() + 0x2020, 0xcc);
            StartNoDescriptor(PXA_FFUART_BASE, 0x2000, 0x6002c010);
            Write(kDma, 0xd0000000);  // RUN | NODESCFETCH | EORIRQEN
            for (unsigned i = 0; i < count; ++i) {
                client.next = 0x31 + i;
                pxaUartProcess(uart);
            }
            EXPECT_TRUE(pxaUartTaskRequired(uart));
            for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
            pxaDmaPeriodic(dma);
            for (unsigned i = 0; i < count; ++i) EXPECT_EQ(bytes[0x2000 + i], 0x31u + i);
            EXPECT_EQ(bytes[0x2000 + count], 0xcc);
            EXPECT_EQ(Read(kDma + 0x208), 0x2000u + count);
            EXPECT_EQ(Read(kDma + 0x20c) & 0x1fff, 16u - count);
            EXPECT_EQ(Read(kDma) & 0x80000200, 0x80000200u);
            EXPECT_TRUE(Read(kDma + 0xf0) & 1);
            Write(kDma, 0xd0000200);  // EORINT is write-one-to-clear
            EXPECT_FALSE(Read(kDma + 0xf0) & 1);
            Write(kDma, 0x40000000);  // stop before reprogramming
        }
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartReceiveTimeoutUsesTheConfiguredCharacterTime) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x80);
        Write(PXA_FFUART_BASE + 0x0c, 0x83);  // DLAB, eight data bits
        Write(PXA_FFUART_BASE, 96);            // approximately 9,600 baud
        Write(PXA_FFUART_BASE + 4, 0);
        Write(PXA_FFUART_BASE + 0x0c, 3);
        Write(PXA_FFUART_BASE + 8, 0x71);
        Write(PXA_FFUART_BASE + 4, 0xc0);
        client.next = 0x55;
        pxaUartProcess(uart);
        constexpr uint32_t ticks = (32ull * 20 * 96 * 102400 * 21 + 312000000 - 1) / 312000000;
        for (unsigned i = 1; i < ticks; ++i) pxaUartProcess(uart);
        EXPECT_FALSE(Read(kDma) & 0x100);
        EXPECT_TRUE(pxaUartTaskRequired(uart));
        pxaUartProcess(uart);
        EXPECT_TRUE(Read(kDma) & 0x100);
        (void)Read(PXA_FFUART_BASE);

        Write(PXA_FFUART_BASE + 8, 0x41);
        Write(PXA_FFUART_BASE + 4, 0x50);  // RTOIE without RAVIE
        client.next = 0x66;
        pxaUartProcess(uart);
        for (unsigned i = 0; i < ticks; ++i) pxaUartProcess(uart);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 0x0cu);
        (void)Read(PXA_FFUART_BASE);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 8) & 0x0f, 1u);
        std::free(uart);
    }

    TEST_F(PxaDmaTest, EnablingUartTimeoutSchedulesPreviouslyIdleReceiveData) {
        unsigned schedules = 0;
        const auto reschedule = +[](void* data, uint32_t task) {
            if (task == RESCHEDULE_TASK_UART) ++*static_cast<unsigned*>(data);
        };
        UartClient client;
        auto* uart = pxaUartInit(mem, {reschedule, &schedules}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(PXA_FFUART_BASE + 8, 0x41);
        Write(PXA_FFUART_BASE + 4, 0x40);
        client.next = 0x66;
        pxaUartProcess(uart);
        ASSERT_FALSE(pxaUartTaskRequired(uart));
        schedules = 0;
        Write(PXA_FFUART_BASE + 4, 0x50);
        EXPECT_GT(schedules, 0u);
        EXPECT_TRUE(pxaUartTaskRequired(uart));
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartDmaEorTracksDataArrivingBeforeTheGrantAndSurvivesSnapshot) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x80);
        Write(PXA_FFUART_BASE + 8, 0x71);
        Write(PXA_FFUART_BASE + 4, 0xc0);
        StartNoDescriptor(PXA_FFUART_BASE, 0x2000, 0x6002c010);
        client.next = 0x11;
        pxaUartProcess(uart);
        for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
        client.next = 0x22;
        pxaUartProcess(uart);
        UartDmaState target{uart, dma};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        (void)Read(PXA_FFUART_BASE);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        pxaDmaPeriodic(dma);
        EXPECT_EQ(bytes[0x2000], 0x11);
        EXPECT_EQ(bytes[0x2001], 0x22);
        EXPECT_TRUE(Read(kDma) & 0x200);
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartDmaWatermarkCancelsAnUnservicedTrailingEorAcrossRestore) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x80);
        Write(PXA_FFUART_BASE + 8, 0x71);  // Packed bus, trailing bytes, watermark 8.
        Write(PXA_FFUART_BASE + 4, 0xc0);
        StartNoDescriptor(PXA_FFUART_BASE, 0x2000, 0x6001c020);  // Burst 8, length 32.
        for (unsigned i = 0; i < 3; ++i) {
            client.next = i + 1;
            pxaUartProcess(uart);
        }
        for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
        EXPECT_TRUE(Read(kDma) & 0x100);  // Trailing-byte request awaiting a DMA grant.
        for (unsigned i = 3; i < 8; ++i) {
            client.next = i + 1;
            pxaUartProcess(uart);
        }
        UartDmaState target{uart, dma};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        Write(PXA_FFUART_BASE + 8, 0x73);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        std::fill(bytes.begin() + 0x2000, bytes.begin() + 0x2020, 0xa5);
        pxaDmaPeriodic(dma);
        EXPECT_FALSE(Read(kDma) & 0x200);  // A watermark grant is ordinary data, not EOR.
        EXPECT_EQ(Read(kDma + 0x20c) & 0x1fff, 24u);
        EXPECT_TRUE(Read(kDma) & 0x80000000);
        EXPECT_FALSE(Read(kDma) & 0x100);
        for (unsigned i = 0; i < 8; ++i) EXPECT_EQ(bytes[0x2000 + i], i + 1);
        for (unsigned i = 8; i < 32; ++i) EXPECT_EQ(bytes[0x2000 + i], 0xa5);
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartDmaEndOfChainSignalsOnlyForRemainingReceiveData) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x80);
        Write(PXA_FFUART_BASE + 8, 0x71);
        Write(PXA_FFUART_BASE + 4, 0xd0);
        Write(PXA_FFUART_BASE + 0x10, 8);
        StartNoDescriptor(PXA_FFUART_BASE, 0x2000, 0x6002c004);
        for (unsigned i = 0; i < 6; ++i) {
            client.next = i + 1;
            pxaUartProcess(uart);
        }
        for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(Read(PXA_FFUART_BASE + 0x24), 2u);
        EXPECT_TRUE(Read(PXA_FFUART_BASE + 8) & 0x20);
        EXPECT_FALSE(Read(PXA_FFUART_BASE + 8) & 0x20);  // IIR read clears EOC
        EXPECT_EQ(Read(PXA_FFUART_BASE) & 0xffff, 0x0605u);
        StartNoDescriptor(PXA_FFUART_BASE, 0x2100, 0x6002c004);
        for (unsigned i = 0; i < 4; ++i) {
            client.next = i + 1;
            pxaUartProcess(uart);
        }
        for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
        pxaDmaPeriodic(dma);
        EXPECT_FALSE(Read(PXA_FFUART_BASE + 8) & 0x20);  // empty FIFO suppresses EOC
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartDmaTransmitSendsTheProgrammedBytes) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, nullptr, UartClient::Write, nullptr, nullptr, &client);
        Write(RequestMap(DMA_CMR_FFUART_TX), 0x80);
        Write(PXA_FFUART_BASE + 8, 0x61);
        Write(PXA_FFUART_BASE + 4, 0xc0);
        for (unsigned i = 0; i < 4; ++i) bytes[0x1000 + i] = 0x41 + i;
        StartNoDescriptor(0x1000, PXA_FFUART_BASE, 0x9001c004);
        pxaDmaPeriodic(dma);
        for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
        EXPECT_EQ(client.sent, (std::vector<uint8_t>{0x41, 0x42, 0x43, 0x44}));
        std::free(uart);
    }

    TEST_F(PxaDmaTest, UartDmaEorJumpsOrStopsDescriptorChannels) {
        UartClient client;
        auto* uart = pxaUartInit(mem, {Reschedule, nullptr}, ic, dma, PXA_FFUART_BASE,
                                 PXA_I_FFUART, DMA_CMR_FFUART_RX);
        pxaUartSetFuncs(uart, UartClient::Read, nullptr, nullptr, nullptr, &client);
        Write(RequestMap(DMA_CMR_FFUART_RX), 0x80);
        Write(PXA_FFUART_BASE + 8, 0x71);
        Write(PXA_FFUART_BASE + 4, 0xc0);
        const uint32_t first[] = {0x1100, PXA_FFUART_BASE, 0x2000, 0x6002c010};
        const uint32_t second[] = {1, PXA_FFUART_BASE, 0x3000, 0x6002c010};
        std::memcpy(bytes.data() + 0x1000, first, sizeof(first));
        std::memcpy(bytes.data() + 0x1100, second, sizeof(second));
        for (uint32_t mode : {0x08000000u, 0x0c000000u}) {
            SCOPED_TRACE(mode);
            Write(kDma, 0x00000200);  // stop and clear previous EOR
            Write(kDma + 0x200, 0x1000);
            Write(kDma, 0x80000000 | mode);
            client.next = 0x5a;
            pxaUartProcess(uart);
            for (unsigned i = 0; i < 4; ++i) pxaUartProcess(uart);
            pxaDmaPeriodic(dma);
            EXPECT_TRUE(Read(kDma) & 0x200);
            if (mode & 0x04000000) {
                EXPECT_FALSE(Read(kDma) & 0x80000000);
                EXPECT_EQ(Read(kDma + 0x208), 0x2001u);
            } else {
                EXPECT_TRUE(Read(kDma) & 0x80000000);
                EXPECT_EQ(Read(kDma + 0x208), 0x3000u);
            }
        }
        std::free(uart);
    }

    TEST_F(PxaDmaTest, SspDmaMovesOneSamplePerBusTransfer) {
        auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, PXA_SSP1_BASE,
                               PXA_I_SSP, DMA_CMR_SSP_RX);
        Write(RequestMap(DMA_CMR_SSP_RX), 0x80);
        Write(RequestMap(DMA_CMR_SSP_TX), 0x80);
        for (unsigned width : {2u, 4u}) {
            SCOPED_TRACE(width);
            Write(PXA_SSP1_BASE, 0);  // clear the FIFOs
            Write(PXA_SSP1_BASE + 4, (1u << 20) | (1u << 21) | 4);  // DMA, loopback
            Write(PXA_SSP1_BASE, width == 2 ? 0x8f : 0x00100097); // 16 / 24 bits
            for (unsigned i = 0; i < width * 2; ++i) bytes[0x1000 + i] = i + 1;
            const uint32_t widthBits = width == 2 ? 0x8000 : 0xc000;
            StartNoDescriptor(0x1000, PXA_SSP1_BASE + 0x10,
                              0x90010000 | widthBits | (width * 2));
            pxaDmaPeriodic(dma);
            pxaSspPeriodic(ssp);
            pxaSspPeriodic(ssp);
            StartNoDescriptor(PXA_SSP1_BASE + 0x10, 0x2000,
                              0x60010000 | widthBits | (width * 2));
            pxaDmaPeriodic(dma);
            EXPECT_EQ(bytes[0x2000], 1);
            EXPECT_EQ(bytes[0x2001], 2);
            EXPECT_EQ(bytes[0x2000 + width], 1u + width);
            EXPECT_EQ(bytes[0x2001 + width], 2u + width);
            EXPECT_EQ(Read(kDma) & 0x80000009, 8u);
            EXPECT_TRUE(Read(PXA_SSP1_BASE + 8) & (1u << 20));
        }
        std::free(ssp);
    }

    TEST_F(PxaDmaTest, SspDmaTimeoutDrainsTrailingSamplesAndSignalsEor) {
        auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, PXA_SSP1_BASE,
                               PXA_I_SSP, DMA_CMR_SSP_RX);
        Write(RequestMap(DMA_CMR_SSP_RX), 0x80);
        Write(PXA_SSP1_BASE + 0x28, 500); // two 102.4-kHz batches at nominal PCLK
        Write(PXA_SSP1_BASE + 4, (1u << 22) | (1u << 20) | (7u << 10) | 4);
        Write(PXA_SSP1_BASE, 0x8f);
        StartNoDescriptor(PXA_SSP1_BASE + 0x10, 0x2000, 0x60018010);
        Write(PXA_SSP1_BASE + 0x10, 0x1234);
        pxaSspPeriodic(ssp);
        EXPECT_TRUE(pxaSspTaskRequired(ssp));
        pxaSspPeriodic(ssp);
        EXPECT_FALSE(Read(kDma) & 0x100);
        pxaSspPeriodic(ssp);
        EXPECT_TRUE(Read(kDma) & 0x100);
        pxaDmaPeriodic(dma);
        EXPECT_EQ(bytes[0x2000], 0x34);
        EXPECT_EQ(bytes[0x2001], 0x12);
        EXPECT_TRUE(Read(kDma) & 0x200);
        EXPECT_TRUE(Read(PXA_SSP1_BASE + 8) & (1u << 19));
        Write(PXA_SSP1_BASE + 8, 1u << 19);
        EXPECT_FALSE(Read(PXA_SSP1_BASE + 8) & (1u << 19));
        std::free(ssp);
    }

    TEST_F(PxaDmaTest, SspTrailingEorContinuesDescriptorsAcrossRestoreOnEveryPort) {
        struct Port { uint32_t base; uint8_t rx; uint8_t irq; };
        for (const auto port : {Port{PXA_SSP1_BASE, DMA_CMR_SSP_RX, PXA_I_SSP},
                                Port{PXA_SSP2_BASE, DMA_CMR_SSP2_RX, PXA_I_SSP2},
                                Port{PXA_SSP3_BASE, DMA_CMR_SSP3_RX, PXA_I_SSP3}}) {
            SCOPED_TRACE(port.base);
            auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, port.base,
                                   port.irq, port.rx);
            Write(RequestMap(port.rx), 0x80);
            Write(port.base + 0x28, 500);
            Write(port.base + 4, (1u << 22) | (1u << 20) | (7u << 10) | 4);
            Write(port.base, 0x8f);  // 16-bit loopback, watermark 8 samples.
            const uint32_t first[] = {0x1100, port.base + 0x10, 0x2000, 0x60228010};
            const uint32_t second[] = {1, port.base + 0x10, 0x3000, 0x60228010};
            std::memcpy(bytes.data() + 0x1000, first, sizeof(first));
            std::memcpy(bytes.data() + 0x1100, second, sizeof(second));
            Write(kDma, 0x208);  // Stop and clear previous EOR/STOP status.
            Write(kDma + 0x200, 0x1000);
            Write(kDma, 0x88000000);  // Descriptor mode, EORJMPEN.

            SspDmaState target{ssp, dma};
            for (unsigned packet = 0; packet < 2; ++packet) {
                SCOPED_TRACE(packet);
                const unsigned samples = packet + 2;
                const uint32_t destination = packet ? 0x3000 : 0x2000;
                Write(kDma, 0x88000200);  // Acknowledge the preceding EOR, retaining RUN.
                for (unsigned i = 0; i < samples; ++i) {
                    Write(port.base + 0x10, 0x1230 + i);
                    pxaSspPeriodic(ssp);
                }
                EXPECT_FALSE(Read(kDma) & 0x100);
                pxaSspPeriodic(ssp);
                EXPECT_FALSE(Read(kDma) & 0x100);
                pxaSspPeriodic(ssp);
                EXPECT_TRUE(Read(kDma) & 0x100);
                Savestate<ChunkType> state;
                ASSERT_TRUE(state.Save(target));
                Write(port.base, 0);  // Destroy FIFO and timeout state before restoring.
                EXPECT_FALSE(Read(kDma) & 0x100);
                SavestateLoader<ChunkType> loader;
                ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
                EXPECT_TRUE(Read(kDma) & 0x100);
                std::fill(bytes.begin() + destination, bytes.begin() + destination + 16, 0xa5);
                pxaDmaPeriodic(dma);
                for (unsigned i = 0; i < samples; ++i) {
                    EXPECT_EQ(bytes[destination + 2 * i], 0x30 + i);
                    EXPECT_EQ(bytes[destination + 2 * i + 1], 0x12);
                }
                for (unsigned i = samples * 2; i < 16; ++i)
                    EXPECT_EQ(bytes[destination + i], 0xa5);  // No fabricated tail samples.
                EXPECT_TRUE(Read(kDma) & 0x200);
                EXPECT_FALSE(Read(kDma) & 4);  // Partial EOR is not LEN == 0 / ENDINTR.
                EXPECT_FALSE(Read(kDma) & 0x100);
                if (!packet) {
                    EXPECT_TRUE(Read(kDma) & 0x80000000);
                    EXPECT_EQ(Read(kDma + 0x208), 0x3000u);
                    EXPECT_EQ(Read(kDma + 0x20c) & 0x1fff, 16u);
                    EXPECT_FALSE(Read(port.base + 8) & (1u << 20));
                } else {
                    EXPECT_FALSE(Read(kDma) & 0x80000000);
                    EXPECT_TRUE(Read(port.base + 8) & (1u << 20));
                }
            }
            Write(RequestMap(port.rx), 0);
            std::free(ssp);
        }
    }

    TEST_F(PxaDmaTest, SspTimeoutAfterExactDescriptorEndRequestsEorOnRestart) {
        auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, PXA_SSP1_BASE,
                               PXA_I_SSP, DMA_CMR_SSP_RX);
        Write(RequestMap(DMA_CMR_SSP_RX), 0x80);
        Write(PXA_SSP1_BASE + 0x28, 500);
        Write(PXA_SSP1_BASE + 4, (1u << 22) | (1u << 20) | 4);
        Write(PXA_SSP1_BASE, 0x8f);
        StartNoDescriptor(PXA_SSP1_BASE + 0x10, 0x2000, 0x60018002);
        Write(PXA_SSP1_BASE + 0x10, 0x1234);
        pxaSspPeriodic(ssp);
        pxaDmaPeriodic(dma);  // end the chain before the timeout
        EXPECT_TRUE(Read(PXA_SSP1_BASE + 8) & (1u << 20));
        EXPECT_TRUE(pxaSspTaskRequired(ssp));
        SspDmaState target{ssp, dma};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        pxaSspPeriodic(ssp);
        pxaSspPeriodic(ssp);
        EXPECT_TRUE(Read(kDma) & 0x10);  // request after stop
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_FALSE(Read(kDma) & 0x100);
        pxaSspPeriodic(ssp);
        pxaSspPeriodic(ssp);
        EXPECT_TRUE(Read(kDma) & 0x10);
        StartNoDescriptor(PXA_SSP1_BASE + 0x10, 0x2100, 0x60018002);
        pxaDmaPeriodic(dma);
        EXPECT_TRUE(Read(kDma) & 0x200);
        EXPECT_EQ(Read(kDma + 0x20c) & 0x1fff, 2u);  // no fabricated sample
        std::free(ssp);
    }

    TEST_F(PxaDmaTest, SspDmaRequestsUseIndependentChannelsAndEnables) {
        struct Port { uint32_t base; uint8_t rx; uint8_t irq; };
        for (const auto port : {Port{PXA_SSP1_BASE, DMA_CMR_SSP_RX, PXA_I_SSP},
                                Port{PXA_SSP2_BASE, DMA_CMR_SSP2_RX, PXA_I_SSP2},
                                Port{PXA_SSP3_BASE, DMA_CMR_SSP3_RX, PXA_I_SSP3}}) {
            SCOPED_TRACE(port.base);
            auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, port.base, port.irq, port.rx);
            Write(RequestMap(port.rx), 0x82);
            Write(RequestMap(port.rx + 1), 0x83);
            Write(port.base + 4, (1u << 21) | (1u << 20) | 4); // DMA, loopback
            EXPECT_FALSE(Read(kDma + 12) & 0x100); // disabled port
            Write(port.base, 0x87); // enable, 8 bits
            EXPECT_TRUE(Read(kDma + 12) & 0x100);
            EXPECT_FALSE(Read(kDma + 8) & 0x100);
            Write(port.base + 0x10, 0x5a);
            EXPECT_FALSE(Read(kDma + 12) & 0x100);
            pxaSspPeriodic(ssp);
            EXPECT_TRUE(Read(kDma + 12) & 0x100);
            EXPECT_TRUE(Read(kDma + 8) & 0x100);
            EXPECT_EQ(Read(port.base + 0x10), 0x5au);
            EXPECT_FALSE(Read(kDma + 8) & 0x100);
            Write(port.base + 4, 4);
            EXPECT_FALSE(Read(kDma + 12) & 0x100);
            Write(port.base, 7);
            Write(RequestMap(port.rx), 0);
            Write(RequestMap(port.rx + 1), 0);
            std::free(ssp);
        }
    }

    TEST_F(PxaDmaTest, SspTransfersFullWidthAndOverrunIsWriteOneToClear) {
        auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, PXA_SSP1_BASE,
                               PXA_I_SSP, DMA_CMR_SSP_RX);
        Write(PXA_SSP1_BASE + 4, 4);  // loopback
        struct Sample { uint32_t control; uint32_t mask; };
        for (const auto sample : {Sample{0x87, 0xff}, Sample{0x8f, 0xffff},
                                  Sample{0x100080, 0x1ffff}, Sample{0x10008f, 0xffffffff}}) {
            Write(PXA_SSP1_BASE, sample.control);
            Write(PXA_SSP1_BASE + 0x10, 0xdeadbeef);
            pxaSspPeriodic(ssp);
            EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), 0xdeadbeefu & sample.mask);
        }
        for (unsigned i = 0; i < 17; ++i) {
            Write(PXA_SSP1_BASE + 0x10, i);
            pxaSspPeriodic(ssp);
        }
        EXPECT_TRUE(Read(PXA_SSP1_BASE + 8) & 0x80);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_SSP));
        Write(PXA_SSP1_BASE + 8, 0);
        EXPECT_TRUE(Read(PXA_SSP1_BASE + 8) & 0x80);
        Write(PXA_SSP1_BASE, 0x10008f | (1u << 22));
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_SSP));
        Write(PXA_SSP1_BASE, 0x10008f);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_SSP));
        Write(PXA_SSP1_BASE + 8, 0x80);
        EXPECT_FALSE(Read(PXA_SSP1_BASE + 8) & 0x80);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_SSP));
        std::free(ssp);
    }

    TEST_F(PxaDmaTest, SspSnapshotsPreserveWideFifosAndReadLegacyFifos) {
        auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, PXA_SSP1_BASE,
                               PXA_I_SSP, DMA_CMR_SSP_RX);
        Write(PXA_SSP1_BASE + 4, 4);
        Write(PXA_SSP1_BASE, 0x10008f);
        Write(PXA_SSP1_BASE + 0x10, 0xdeadbeef);
        pxaSspPeriodic(ssp);
        Write(PXA_SSP1_BASE + 0x10, 0x87654321);
        SspState target{ssp};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), 0xdeadbeefu);
        pxaSspPeriodic(ssp);
        EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), 0x87654321u);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), 0xdeadbeefu);
        pxaSspPeriodic(ssp);
        EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), 0x87654321u);

        OldSspState legacy;
        Savestate<ChunkType> oldState;
        ASSERT_TRUE(oldState.Save(legacy));
        SavestateLoader<ChunkType> oldLoader;
        ASSERT_TRUE(oldLoader.Load(oldState.GetBuffer(), oldState.GetSize(), target));
        EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), 0xbeefu);
        pxaSspPeriodic(ssp);
        EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), 0xcafeu);
        std::free(ssp);
    }

    TEST_F(PxaDmaTest, SspClientReceivesTheConfiguredWidthAndAllDataBits) {
        struct Client {
            uint_fast8_t bits = 0;
            uint_fast32_t sent = 0;
            static uint_fast32_t Transfer(void* data, uint_fast8_t bits, uint_fast32_t sent) {
                auto* self = static_cast<Client*>(data);
                self->bits = bits;
                self->sent = sent;
                return sent ^ 0xffffffffu;
            }
        } client;
        auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, PXA_SSP1_BASE,
                               PXA_I_SSP, DMA_CMR_SSP_RX);
        ASSERT_TRUE(pxaSspAddClient(ssp, Client::Transfer, &client));
        struct Sample { uint32_t control, mask, bits; };
        for (const auto sample : {Sample{0x87, 0xff, 8}, Sample{0x8f, 0xffff, 16},
                                  Sample{0x100080, 0x1ffff, 17}, Sample{0x10008f, 0xffffffff, 32}}) {
            Write(PXA_SSP1_BASE, sample.control);
            Write(PXA_SSP1_BASE + 0x10, 0xdeadbeef);
            pxaSspPeriodic(ssp);
            EXPECT_EQ(client.bits, sample.bits);
            EXPECT_EQ(client.sent, 0xdeadbeefu & sample.mask);
            EXPECT_EQ(Read(PXA_SSP1_BASE + 0x10), (~0xdeadbeefu) & sample.mask);
        }
        std::free(ssp);
    }

    TEST_F(PxaDmaTest, I2sServiceThresholdsAndInterruptMasksFollowControl) {
        constexpr uint32_t base = 0x40400000;
        auto* i2s = pxaI2sInit(mem, ic, dma);
        Write(RequestMap(DMA_CMR_I2S_RX), 0x82);
        Write(RequestMap(DMA_CMR_I2S_TX), 0x83);
        Write(base, 0x0100); // TX threshold 1, disabled
        EXPECT_FALSE(Read(base + 0x0c) & 0x08);
        Write(base + 0x14, 0x18); // allow service interrupts
        Write(base, 0x0101);
        EXPECT_TRUE(Read(base + 0x0c) & 0x08);
        EXPECT_TRUE(Read(kDma + 12) & 0x100);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_I2S));
        Write(base + 0x80, 0x1111);
        EXPECT_TRUE(Read(base + 0x0c) & 0x08); // one entry <= TFTH
        Write(base + 0x80, 0x2222);
        EXPECT_FALSE(Read(base + 0x0c) & 0x08);
        EXPECT_FALSE(Read(kDma + 12) & 0x100);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_I2S));
        pxaI2sPeriodic(i2s); // one TX entry consumed, one RX entry
        EXPECT_TRUE(Read(base + 0x0c) & 0x18);
        EXPECT_TRUE(Read(kDma + 8) & 0x100);
        EXPECT_TRUE(Read(kDma + 12) & 0x100);
        Write(base + 0x14, 0);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_I2S));
        EXPECT_EQ(Read(base + 0x80), 0x1111u);
        EXPECT_FALSE(Read(kDma + 8) & 0x100);
        Write(base, 0x0100);
        EXPECT_FALSE(Read(kDma + 12) & 0x100);
        std::free(i2s);
    }

    TEST_F(PxaDmaTest, I2sCleanShutdownDrainsAndPadsTheReceiveFifo) {
        constexpr uint32_t base = 0x40400000;
        auto* i2s = pxaI2sInit(mem, ic, dma);
        Write(RequestMap(DMA_CMR_I2S_RX), 0x80);
        Write(RequestMap(DMA_CMR_I2S_TX), 0x83);
        EXPECT_FALSE(Read(base + 0x0c) & 2); // RNE means receive FIFO is not empty
        Write(base + 0x14, 0x18);
        Write(base, 0x3001); // RX trigger four words, enabled
        Write(base + 0x80, 0x11223344);
        Write(base + 0x80, 0x55667788);
        pxaI2sPeriodic(i2s); // one transmitted and recorded, one still queued
        EXPECT_TRUE(Read(base + 0x0c) & 2);
        Write(base, 0x3000); // request clean shutdown
        EXPECT_TRUE(Read(base + 0x0c) & 0x80);
        EXPECT_EQ((Read(base + 0x0c) >> 12) & 15, 4u); // pad to RX threshold
        EXPECT_TRUE(Read(kDma) & 0x100);
        EXPECT_FALSE(Read(kDma + 12) & 0x100);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_I2S));
        Write(base + 4, 0x10); // writes are ignored while shutdown is pending
        EXPECT_EQ(Read(base + 4), 0u);

        I2sState target{i2s};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        pxaI2sPeriodic(i2s); // drain the last transmitted word
        StartNoDescriptor(base + 0x80, 0x2000, 0x6002c010); // 16-byte RX DMA burst
        pxaDmaPeriodic(dma);
        uint32_t received[4] = {};
        std::memcpy(received, bytes.data() + 0x2000, sizeof(received));
        EXPECT_EQ(received[0], 0x11223344u);
        for (unsigned i = 1; i < 4; ++i) EXPECT_EQ(received[i], 0u);
        EXPECT_FALSE(Read(base + 0x0c) & (0x80 | 0x10 | 2));
        EXPECT_FALSE(Read(kDma) & 0x100);
        EXPECT_EQ(Read(base + 0x80), 0u);

        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_TRUE(Read(base + 0x0c) & 0x80);
        EXPECT_TRUE(Read(kDma) & 0x100);
        std::free(i2s);
    }

    TEST_F(PxaDmaTest, WatchdogRequestsResetEvenWhenItsInterruptIsMasked) {
        constexpr uint32_t base = 0x40a00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        Write(base + 0x0c, 3);
        Write(base + 0x18, 1);
        EXPECT_EQ(pxaTimrTicksToNextInterrupt(timer), 3u);
        pxaTimrTick(timer, 2);
        EXPECT_FALSE(pxaTimrTakeWatchdogReset(timer));
        pxaTimrTick(timer, 1);
        EXPECT_TRUE(pxaTimrTakeWatchdogReset(timer));
        EXPECT_FALSE(Read(base + 0x14) & 8); // watchdog takes reset path, not M3
        Write(base + 0x10, 0xfffffffdu);
        Write(base + 0x0c, 1);
        pxaTimrTick(timer, 4); // match across wrap in a batch
        EXPECT_TRUE(pxaTimrTakeWatchdogReset(timer));
        std::free(timer);
    }

    TEST_F(PxaDmaTest, TimerCounterWriteMatchesAndStatusClearIsSticky) {
        constexpr uint32_t base = 0x40a00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        Write(base, 7);
        Write(base + 0x1c, 1);
        Write(base + 0x10, 7);
        EXPECT_TRUE(Read(base + 0x14) & 1);
        Write(base + 0x14, 1);
        EXPECT_FALSE(Read(base + 0x14) & 1);
        pxaTimrTick(timer, 4);
        EXPECT_FALSE(Read(base + 0x14) & 1); // old equality does not match again
        std::free(timer);
    }

    TEST_F(PxaDmaTest, Pxa270ExtendedClockUsesItsOwnTimerFrequency) {
        constexpr uint32_t base = 0x40a00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        Write(base + 0xc0, 0xc4); // channel 4, 1 MHz, periodic
        Write(base + 0x40, 0); // writing OSCR starts the counter
        pxaTimrTick(timer, 3250000);
        EXPECT_EQ(Read(base + 0x10), 3250000u);
        EXPECT_EQ(Read(base + 0x40), 1000000u);
        std::free(timer);
    }

    TEST_F(PxaDmaTest, ExtendedTimerStopsOneShotsAndResetsPeriodicCounters) {
        constexpr uint32_t base = 0x40a00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        Write(base + 0x80, 5);
        Write(base + 0xc0, 0x84); // 1 MHz, one shot, no reset
        Write(base + 0x1c, 1u << 4);
        Write(base + 0x40, 0);
        pxaTimrTick(timer, 325);
        EXPECT_EQ(Read(base + 0x40), 5u);
        EXPECT_TRUE(Read(base + 0x14) & (1u << 4));
        pxaTimrTick(timer, 325);
        EXPECT_EQ(Read(base + 0x40), 5u);

        Write(base + 0x14, 1u << 4);
        Write(base + 0xc0, 0xcc); // periodic, reset at match
        Write(base + 0x40, 0);    // restart
        pxaTimrTick(timer, 88);   // 27 derived increments
        EXPECT_EQ(Read(base + 0x40), 2u);
        EXPECT_TRUE(Read(base + 0x14) & (1u << 4));
        std::free(timer);
    }

    TEST_F(PxaDmaTest, ExtendedSharedCountersAndSnapshotRegister) {
        constexpr uint32_t base = 0x40a00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        Write(base + 0x90, 100);  // OSMR8
        Write(base + 0xd0, 0xc4); // OSCR8, periodic 1 MHz
        Write(base + 0x98, 5);    // OSMR10
        Write(base + 0xd8, 0);    // C=0, compare against OSCR8
        Write(base + 0xd4, 0x200); // snapshot OSCR8 when OSCR9 is read
        Write(base + 0x1c, 1u << 10);
        Write(base + 0x50, 0);
        pxaTimrTick(timer, 17); // five increments
        EXPECT_EQ(Read(base + 0x50), 5u);
        EXPECT_TRUE(Read(base + 0x14) & (1u << 10));
        (void)Read(base + 0x54);
        EXPECT_EQ(Read(base + 0x20), 5u);
        TimerState target{timer};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        pxaTimrTick(timer, 10);
        (void)Read(base + 0x54);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(base + 0x50), 5u);
        EXPECT_EQ(Read(base + 0x20), 5u);
        std::free(timer);
    }

    TEST_F(PxaDmaTest, ExtendedTimerBatchMatchesIndividualTicks) {
        constexpr uint32_t base = 0x40a00000;
        auto* secondMem = memInit();
        auto* secondIc = pxaIcInit(nullptr, secondMem, nullptr, 0);
        uint32_t mask = 1;
        ASSERT_TRUE(memAccess(secondMem, 0x40d00014, 4, true, &mask));
        auto* batched = pxaTimrInit(mem, ic, true);
        auto* stepped = pxaTimrInit(secondMem, secondIc, true);
        auto writeBoth = [&](uint32_t offset, uint32_t value) {
            uint32_t other = value;
            ASSERT_TRUE(memAccess(mem, base + offset, 4, true, &value));
            ASSERT_TRUE(memAccess(secondMem, base + offset, 4, true, &other));
        };
        for (uint32_t control : {0x84u, 0x8cu, 0xc4u, 0xccu}) {
            writeBoth(0x14, 0xfff);
            writeBoth(0x80, 5);
            writeBoth(0x84, 3);  // channel 5 shares counter 4
            writeBoth(0xc4, 0);
            writeBoth(0xc0, control);
            writeBoth(0x1c, (1u << 4) | (1u << 5));
            writeBoth(0x40, 0);
            pxaTimrTick(batched, 325);
            for (unsigned i = 0; i < 325; ++i) pxaTimrTick(stepped, 1);
            uint32_t counter = 0, status = 0;
            ASSERT_TRUE(memAccess(secondMem, base + 0x40, 4, false, &counter));
            ASSERT_TRUE(memAccess(secondMem, base + 0x14, 4, false, &status));
            EXPECT_EQ(Read(base + 0x40), counter) << control;
            EXPECT_EQ(Read(base + 0x14), status) << control;
        }
        std::free(batched);
        std::free(stepped);
        std::free(secondIc);
        std::free(secondMem);
    }

    TEST_F(PxaDmaTest, ExtendedTimerWakeEstimateAccountsForSharedCounterReset) {
        constexpr uint32_t base = 0x40a00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        Write(base + 0x80, 5);     // periodic reset at 5
        Write(base + 0x84, 3);     // shared compare at 3
        Write(base + 0xc0, 0xcc);
        Write(base + 0xc4, 0);
        Write(base + 0x1c, 1u << 5);
        Write(base + 0x40, 4);     // reset after one, then match after three
        EXPECT_EQ(pxaTimrTicksToNextInterrupt(timer), 13u);
        pxaTimrTick(timer, 13);
        EXPECT_TRUE(Read(base + 0x14) & (1u << 5));
        Write(base + 0x14, 1u << 5);
        Write(base + 0x84, 7);     // reset at 5 makes 7 unreachable
        EXPECT_EQ(pxaTimrTicksToNextInterrupt(timer), UINT32_MAX);
        std::free(timer);
    }

    TEST_F(PxaDmaTest, UnsupportedUsbEndpointFifosReturnBusFaults) {
        constexpr uint32_t base = 0x40600000;
        auto* udc = pxa270UdcInit(mem, ic, dma);
        uint32_t value = 0x12345678;
        EXPECT_FALSE(memAccess(mem, base + 0x300, 4, false, &value));
        EXPECT_FALSE(memAccess(mem, base + 0x35c, 4, true, &value));
        Write(base + 4, 0x12345678);
        EXPECT_EQ(Read(base + 4), 0x12345678u);
        std::free(udc);
    }

    TEST_F(PxaDmaTest, Pxa270PeripheralSnapshotsRestoreRegistersKeysAndInterrupts) {
        constexpr uint32_t imcBase = 0x58000000, keypadBase = 0x41500000, usbBase = 0x40600000;
        auto* imc = pxaImcInit(mem);
        auto* keypad = pxaKpcInit(mem, ic);
        auto* usb = pxa270UdcInit(mem, ic, dma);
        Write(imcBase, 0x123456);
        Write(usbBase + 4, 0x87654321);
        Write(usbBase + 0x404, 0x1234567);
        Write(keypadBase, 3); // enable direct keys and their interrupt
        Write(keypadBase + 0x48, 0x1234);
        pxaKpcDirectKeyChange(keypad, 0, true);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_KEYPAD));
        Pxa270PeripheralState target{imc, keypad, usb};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        Write(imcBase, 0);
        Write(usbBase + 4, 0);
        Write(usbBase + 0x404, 0);
        pxaKpcDirectKeyChange(keypad, 0, false);
        (void)Read(keypadBase); // clear the interrupt
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_KEYPAD));
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(imcBase), 0x123456u & 0x00ff0fffu);
        EXPECT_EQ(Read(usbBase + 4), 0x87654321u);
        EXPECT_EQ(Read(usbBase + 0x404), 0x1234567u);
        EXPECT_EQ(Read(keypadBase + 0x48), 0x1234u);
        EXPECT_EQ(Read(keypadBase + 8) & 0xff, 0xfeu);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_KEYPAD));

        EmptyState empty;
        Savestate<ChunkType> oldState;
        ASSERT_TRUE(oldState.Save(empty));
        SavestateLoader<ChunkType> oldLoader;
        ASSERT_TRUE(oldLoader.Load(oldState.GetBuffer(), oldState.GetSize(), target));
        EXPECT_EQ(Read(imcBase), 0u);
        EXPECT_EQ(Read(usbBase + 4), 0u);
        EXPECT_EQ(Read(usbBase + 0x20), 0x30000u);
        EXPECT_EQ(Read(keypadBase + 0x48), 0x64u);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_KEYPAD));
        std::free(imc);
        std::free(keypad);
        std::free(usb);
    }

    TEST_F(PxaDmaTest, CameraSnapshotContinuesActiveFrameOnFreshInstance) {
        constexpr uint32_t base = 0x50000000;
        auto* camera = pxaCifInit(mem, dma, ic, nullptr, false);
        const uint8_t rgb[] = {255, 0, 0, 0, 0, 255, 0, 255, 0, 255, 255, 255,
                               20, 40, 60, 90, 120, 150, 200, 30, 70, 5, 15, 25};
        ASSERT_TRUE(pxaCifSetRgbImage(camera, rgb, 4, 2, 12));
        Write(base + 4, 3u << 15); // four pixels per line
        Write(base + 0x0c, 1);    // two lines
        Write(base, 0x900003ff);  // enable capture and DMA
        (void)Read(base + 0x28);
        EXPECT_EQ(pxaCifSavestateFrameBytes(camera), 16u);
        CameraState target{camera};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        const uint32_t nextWord = Read(base + 0x28);
        ASSERT_NE(nextWord, 0u);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(base + 0x28), nextWord);

        auto* otherMem = memInit();
        auto* otherIc = pxaIcInit(nullptr, otherMem, nullptr, 0);
        uint32_t mask = 1;
        ASSERT_TRUE(memAccess(otherMem, 0x40d00014, 4, true, &mask));
        auto* otherDma = pxaDmaInit(otherMem, {Reschedule, nullptr}, otherIc);
        auto* otherCamera = pxaCifInit(otherMem, otherDma, otherIc, nullptr, false);
        CameraState fresh{otherCamera};
        SavestateLoader<ChunkType> freshLoader;
        ASSERT_TRUE(freshLoader.Load(state.GetBuffer(), state.GetSize(), fresh));
        uint32_t restoredWord = 0;
        ASSERT_TRUE(memAccess(otherMem, base + 0x28, 4, false, &restoredWord));
        EXPECT_EQ(restoredWord, nextWord);
        std::free(camera);
        std::free(otherCamera);
        std::free(otherDma);
        std::free(otherIc);
        std::free(otherMem);
    }

    TEST_F(PxaDmaTest, CameraSnapshotKeepsFallbackFrameAfterHostImageChanges) {
        constexpr uint32_t base = 0x50000000;
        auto* camera = pxaCifInit(mem, dma, ic, nullptr, false);
        Write(base + 4, 3u << 15);
        Write(base + 0x0c, 1);
        Write(base, 0x100003ff);
        EXPECT_EQ(Read(base + 0x28), 0x69eb69d4u);
        CameraState target{camera};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        uint8_t image[24] = {};
        ASSERT_TRUE(pxaCifSetRgbImage(camera, image, 4, 2, 12));
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(base + 0x28), 0x69eb69d4u);
        std::free(camera);
    }

    TEST_F(PxaDmaTest, CameraSchedulesTheNextFrameAfterFifoCompletion) {
        constexpr uint32_t base = 0x50000000;
        struct Notifications {
            unsigned count = 0;
            static void Callback(void* data, uint32_t task) {
                if (task == RESCHEDULE_TASK_CIF) ++static_cast<Notifications*>(data)->count;
            }
        } notifications;
        auto* camera = pxaCifInit(mem, dma, ic, nullptr, false,
                                  {Notifications::Callback, &notifications});
        Write(base + 4, 3u << 15);
        Write(base + 0x0c, 1);
        Write(base, 0x100003ff);
        for (unsigned i = 0; i < 4; ++i) (void)Read(base + 0x28);
        EXPECT_TRUE(pxaCifTaskRequired(camera));
        EXPECT_EQ(notifications.count, 1u);
        pxaCifPeriodic(camera);
        EXPECT_TRUE(pxaCifTaskRequired(camera));
        pxaCifPeriodic(camera);
        EXPECT_FALSE(pxaCifTaskRequired(camera));
        EXPECT_EQ(Read(base + 0x28), 0x69eb69d4u);
        std::free(camera);
    }

    TEST_F(PxaDmaTest, RtcCounterWritesAndAlarmCrossingsSurviveSnapshots) {
        struct Clock {
            uint64_t now = 1000;
            static uint64_t Read(void* context) { return static_cast<Clock*>(context)->now; }
        } clock;
        constexpr uint32_t base = 0x40900000;
        auto* rtc = pxaRtcInit(mem, ic, Clock::Read, &clock);
        EXPECT_EQ(Read(base), 1000u);
        Write(base, 0x12345678);
        EXPECT_EQ(Read(base), 0x12345678u);
        Write(base + 4, 0x1234567a);
        Write(base + 8, 4); // alarm enable
        clock.now += 1;
        pxaRtcTick(rtc);
        EXPECT_FALSE(Read(base + 8) & 1);
        clock.now += 1;
        pxaRtcTick(rtc);
        EXPECT_TRUE(Read(base + 8) & 1);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_RTC_ALM));
        Write(base + 8, 5);
        EXPECT_FALSE(Read(base + 8) & 1);

        Write(base, 0xfffffffeu);
        Write(base + 4, 1);
        clock.now += 3;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base), 1u);
        EXPECT_TRUE(Read(base + 8) & 1);
        RtcState target{rtc};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        Write(base, 17);
        clock.now += 5;
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(base), 6u); // elapsed host time is retained after restore

        Write(base + 8, 5);
        Write(base + 4, 20);
        clock.now -= 3; // a backwards host-clock adjustment must not look like a wrap
        pxaRtcTick(rtc);
        EXPECT_FALSE(Read(base + 8) & 1);
        std::free(rtc);
    }

    TEST_F(PxaDmaTest, Pxa270PeriodicRtcAlarmsAndWakeAreIndependent) {
        struct Wake {
            unsigned count = 0;
            static void Notify(void* context) { ++static_cast<Wake*>(context)->count; }
        } wake;
        constexpr uint32_t base = 0x40900000;
        auto* rtc = pxaRtcInit(mem, ic, nullptr, nullptr, true);
        pxaRtcSetWakeCallback(rtc, Wake::Notify, &wake);
        Write(base + 0x38, 5);
        Write(base + 8, 0xc000); // periodic counter and alarm enable
        pxaRtcTickMs(rtc, 4);
        EXPECT_EQ(Read(base + 0x34), 4u);
        EXPECT_EQ(wake.count, 0u);
        pxaRtcTickMs(rtc, 1);
        EXPECT_EQ(Read(base + 0x34), 0u);
        EXPECT_EQ(Read(base + 8), 0xe000u);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_RTC_ALM));
        Write(base + 8, 0xe000); // status is write-one-to-clear
        EXPECT_EQ(Read(base + 8), 0xc000u);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_RTC_ALM));
        pxaRtcTickMs(rtc, 12);
        EXPECT_EQ(Read(base + 0x34), 2u);
        EXPECT_TRUE(Read(base + 8) & 0x2000);

        Write(base + 8, 0x2000); // disable the counter and clear its status
        pxaRtcTickMs(rtc, 30);
        EXPECT_EQ(Read(base + 0x34), 2u);
        Write(base + 0x38, 3); // writing the alarm resets the counter
        Write(base + 8, 0x8000); // wake on match even with alarm IRQ disabled
        unsigned priorWake = wake.count;
        pxaRtcTickMs(rtc, 3);
        EXPECT_EQ(wake.count, priorWake + 1);
        EXPECT_EQ(Read(base + 8), 0x8000u);
        EXPECT_FALSE(Read(0x40d00010) & (1u << PXA_I_RTC_ALM));
        std::free(rtc);
    }

    TEST_F(PxaDmaTest, Pxa270StopwatchAlarmsAndPhaseSurviveSnapshot) {
        constexpr uint32_t base = 0x40900000;
        auto* rtc = pxaRtcInit(mem, ic, nullptr, nullptr, true);
        Write(base + 0x2c, 3);     // 0.03 seconds
        Write(base + 0x30, 0x82);  // 1.02 seconds
        Write(base + 8, 0x1a00);   // stopwatch and both alarm enables
        pxaRtcTickMs(rtc, 29);
        EXPECT_EQ(Read(base + 0x28), 2u);
        RtcState target{rtc};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        pxaRtcTickMs(rtc, 1);
        EXPECT_EQ(Read(base + 0x28), 3u);
        EXPECT_TRUE(Read(base + 8) & 0x100);

        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(base + 8), 0x1a00u);
        pxaRtcTickMs(rtc, 1);
        EXPECT_EQ(Read(base + 0x28), 3u);
        EXPECT_TRUE(Read(base + 8) & 0x100);
        pxaRtcTickMs(rtc, 990);
        EXPECT_EQ(Read(base + 0x28), 0x82u);
        EXPECT_TRUE(Read(base + 8) & 0x400);
        Write(base + 8, 0x1f00);  // clear both alarm flags, retain controls
        EXPECT_EQ(Read(base + 8), 0x1a00u);
        Write(base + 8, 0);
        pxaRtcTickMs(rtc, 100);
        EXPECT_EQ(Read(base + 0x28), 0x82u);
        Write(base + 0x2c, 4);
        EXPECT_EQ(Read(base + 0x28), 0u);
        std::free(rtc);
    }

    TEST_F(PxaDmaTest, Pxa270CalendarStagesYearWritesAndMatchesLeapDay) {
        struct Clock {
            uint64_t now = 100;
            static uint64_t Read(void* context) { return static_cast<Clock*>(context)->now; }
        } clock;
        constexpr uint32_t base = 0x40900000;
        auto* rtc = pxaRtcInit(mem, ic, Clock::Read, &clock, true);
        const uint32_t leapDate = (2024u << 9) | (2u << 5) | 28;
        const uint32_t dayBefore = (4u << 20) | (4u << 17) | (23u << 12) | (59u << 6) | 58;
        Write(base + 0x14, leapDate);
        EXPECT_EQ(Read(base + 0x14), (2000u << 9) | (1u << 5) | 1);
        Write(base + 0x10, dayBefore); // commits year and time together
        EXPECT_EQ(Read(base + 0x14), leapDate);

        const uint32_t alarmDate = (2024u << 9) | (2u << 5) | 29;
        Write(base + 0x1c, alarmDate);
        EXPECT_EQ(Read(base + 0x1c), 0u);
        Write(base + 0x18, (7u << 20) | (2u << 17));
        EXPECT_EQ(Read(base + 0x1c), alarmDate);
        Write(base + 8, 0x20); // alarm 1 enabled; DOM overrides weekday and week
        ++clock.now;
        pxaRtcTick(rtc);
        EXPECT_FALSE(Read(base + 8) & 0x10);
        ++clock.now;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base + 0x14), alarmDate);
        EXPECT_EQ(Read(base + 0x10), (5u << 20) | (5u << 17));
        EXPECT_TRUE(Read(base + 8) & 0x10);
        EXPECT_TRUE(Read(0x40d00010) & (1u << PXA_I_RTC_ALM));
        Write(base + 8, 0x30);
        EXPECT_FALSE(Read(base + 8) & 0x10);

        // A staged update survives a snapshot without becoming visible early.
        const uint32_t march2 = (2024u << 9) | (3u << 5) | 2;
        Write(base + 0x14, march2);
        RtcState target{rtc};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        Write(base + 0x10, 0);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(base + 0x14), alarmDate);
        Write(base + 0x10, (1u << 20) | (7u << 17) | (23u << 12) | (59u << 6) | 59);
        EXPECT_EQ(Read(base + 0x14), march2);
        Write(base + 0x24, 0); // wildcard date
        Write(base + 0x20, (6u << 20) | (1u << 17)); // first or third Sunday
        Write(base + 8, 0x80);
        ++clock.now;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base + 0x14), (2024u << 9) | (3u << 5) | 3);
        EXPECT_TRUE(Read(base + 8) & 0x40);
        std::free(rtc);
    }

    TEST_F(PxaDmaTest, Pxa270RtcTrimChangesTheClockAndPreservesFraction) {
        struct Clock {
            uint64_t now = 100;
            static uint64_t Read(void* context) { return static_cast<Clock*>(context)->now; }
        } clock;
        constexpr uint32_t base = 0x40900000;
        auto* rtc = pxaRtcInit(mem, ic, Clock::Read, &clock, true);
        Write(base, 1000);
        Write(base + 8, 8);       // 1-Hz interrupt enabled
        Write(base + 0x0c, 16383);  // 32768 / 16384 = 2 Hz
        ++clock.now;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base), 1002u);
        EXPECT_TRUE(Read(base + 8) & 2);
        Write(base + 8, 10);
        Write(base + 0x0c, 65535);  // 32768 / 65536 = 0.5 Hz
        ++clock.now;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base), 1002u);
        EXPECT_FALSE(Read(base + 8) & 2);
        ++clock.now;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base), 1003u);
        EXPECT_TRUE(Read(base + 8) & 2);
        Write(base + 8, 10);
        Write(base + 0x0c, 0);  // divider zero holds the 1-Hz signal high
        clock.now += 27;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base), 1003u);
        EXPECT_FALSE(Read(base + 8) & 2);

        Write(base + 0x0c, (512u << 16) | 32767);
        clock.now += 1023;
        pxaRtcTick(rtc);
        EXPECT_EQ(Read(base), 2025u); // 1022 whole ticks after deleted input clocks
        RtcState target{rtc};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        ++clock.now;
        EXPECT_EQ(Read(base), 2026u);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(base), 2026u);
        Write(base + 0x0c, 0xffffffffu);
        EXPECT_EQ(Read(base + 0x0c), 0x83ffffffu);  // reserved bits read as zero
        Write(base + 0x0c, 0);
        EXPECT_EQ(Read(base + 0x0c), 0x83ffffffu);  // lock prevents modification
        std::free(rtc);
    }

    TEST_F(PxaDmaTest, Pxa255RtcKeepsItsExistingHostClockPolicy) {
        struct Clock {
            uint64_t now = 100;
            static uint64_t Read(void* context) { return static_cast<Clock*>(context)->now; }
        } clock;
        constexpr uint32_t base = 0x40900000;
        auto* rtc = pxaRtcInit(mem, ic, Clock::Read, &clock, false);
        Write(base + 0x0c, 16383);
        ++clock.now;
        EXPECT_EQ(Read(base), 101u);
        std::free(rtc);
    }

    TEST_F(PxaDmaTest, KeypadManualAndSoftwareTriggeredScansUseTheCorrectBits) {
        constexpr uint32_t base = 0x41500000;
        auto* keypad = pxaKpcInit(mem, ic);
        pxaKpcMatrixKeyChange(keypad, 0, 0, true);
        pxaKpcMatrixKeyChange(keypad, 1, 1, true);
        const uint32_t twoRowsAndColumns = (1u << 26) | (1u << 23) | (1u << 12);
        Write(base, twoRowsAndColumns | (1u << 14)); // select only column 1
        EXPECT_EQ(Read(base + 0x18) & 0xff, 2u);
        Write(base, twoRowsAndColumns | (1u << 13)); // select only column 0
        EXPECT_EQ(Read(base + 0x18) & 0xff, 1u);

        Write(base, twoRowsAndColumns | (1u << 30)); // KPC.AS
        EXPECT_EQ(Read(base) & (1u << 30), 0u);
        EXPECT_EQ(Read(base + 0x28), 0x00020001u);
        std::free(keypad);
    }

    TEST_F(PxaDmaTest, LegacyPalmKeypadRecoveryRequiresTheMatchingPinConfiguration) {
        auto* gpio = pxaGpioInit(mem, ic, 2);
        auto* keypad = pxaKpcInit(mem, ic);
        pxaKpcSetGpio(keypad, gpio);
        EXPECT_FALSE(pxaKpcRestoreLegacyPalmMatrix(keypad));
        Write(0x40e0006c, (3u << 2) | (1u << 8) | (1u << 10) | (1u << 12) |
                              (2u << 14) | (2u << 16) | (2u << 18));
        Write(0x40e0010c, (1u << 7) | (1u << 8) | (1u << 9));
        EXPECT_TRUE(pxaKpcRestoreLegacyPalmMatrix(keypad));
        EXPECT_EQ(Read(0x41500000), 0x2d00f800u);
        pxaKpcMatrixKeyChange(keypad, 0, 0, true);
        EXPECT_TRUE(Read(0x41500000) & (1u << 22));
        EXPECT_EQ(Read(0x41500020) & 0x040000ff, 0x04000000u);
        EXPECT_FALSE(pxaKpcRestoreLegacyPalmMatrix(keypad));
        std::free(keypad);
        std::free(gpio);
    }

    TEST_F(PxaDmaTest, ExternalTimerClockAndSynchronizationUseGpioEdges) {
        constexpr uint32_t timerBase = 0x40a00000, gpioBase = 0x40e00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        auto* gpio = pxaGpioInit(mem, ic, 2);
        pxaGpioSetTimer(gpio, timer);
        Write(gpioBase + 0x54, (1u << 22) | (1u << 26)); // EXT_SYNC0 and CLK_EXT
        Write(timerBase + 0x1c, 1u << 4);
        Write(timerBase + 0xc0, 0xd5);  // channel 4: periodic, CLK_EXT, sync 0
        Write(timerBase + 0x80, 3);
        Write(timerBase + 0x40, 0);
        pxaGpioSetState(gpio, 13, true);
        pxaGpioSetState(gpio, 13, true); // not a second edge
        EXPECT_EQ(Read(timerBase + 0x40), 1u);
        pxaGpioSetState(gpio, 13, false);
        pxaGpioSetState(gpio, 13, true);
        EXPECT_EQ(Read(timerBase + 0x40), 2u);
        pxaGpioSetState(gpio, 11, true); // synchronized reset on next clock
        EXPECT_EQ(Read(timerBase + 0x40), 2u);

        TimerState target{timer};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        pxaGpioSetState(gpio, 13, false);
        pxaGpioSetState(gpio, 13, true);
        EXPECT_EQ(Read(timerBase + 0x40), 0u);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        pxaGpioSetState(gpio, 13, false);
        pxaGpioSetState(gpio, 13, true);
        EXPECT_EQ(Read(timerBase + 0x40), 0u);
        for (unsigned i = 0; i < 3; ++i) {
            pxaGpioSetState(gpio, 13, false);
            pxaGpioSetState(gpio, 13, true);
        }
        EXPECT_EQ(Read(timerBase + 0x40), 3u);
        EXPECT_TRUE(Read(timerBase + 0x14) & (1u << 4));
        std::free(gpio);
        std::free(timer);
    }

    TEST_F(PxaDmaTest, SspTransfersClockTheSelectedExtendedTimer) {
        constexpr uint32_t timerBase = 0x40a00000, sspBase = 0x41000000;
        auto* timer = pxaTimrInit(mem, ic, true);
        auto* ssp = pxaSspInit(mem, {Reschedule, nullptr}, ic, dma, sspBase, PXA_I_SSP,
                               DMA_CMR_SSP_RX);
        pxaSspSetTimer(ssp, timer, 1);
        Write(timerBase + 0x1c, (1u << 8) | (1u << 9));
        Write(timerBase + 0xd0, 0xc6);  // OSCR8, SSP1 frame clock
        Write(timerBase + 0x90, 2);
        Write(timerBase + 0x50, 0);
        Write(sspBase, 0x87); // enabled, 8-bit data
        Write(sspBase + 4, 4); // loopback
        Write(sspBase + 0x10, 0x12);
        pxaSspPeriodic(ssp);
        EXPECT_EQ(Read(timerBase + 0x50), 1u);
        Write(sspBase + 0x10, 0x34);
        pxaSspPeriodic(ssp);
        EXPECT_EQ(Read(timerBase + 0x50), 2u);
        EXPECT_TRUE(Read(timerBase + 0x14) & (1u << 8));

        Write(timerBase + 0xd4, 0x1c0); // OSCR9, SSP3 frame clock
        Write(timerBase + 0x94, 1);
        Write(timerBase + 0x54, 0);
        pxaSspSetTimer(ssp, timer, 3);
        Write(sspBase + 0x10, 0x56);
        pxaSspPeriodic(ssp);
        EXPECT_EQ(Read(timerBase + 0x54), 1u);
        EXPECT_TRUE(Read(timerBase + 0x14) & (1u << 9));
        std::free(ssp);
        std::free(timer);
    }

    TEST_F(PxaDmaTest, TimerChannelOutputsToggleAndRestoreThroughGpio) {
        constexpr uint32_t timerBase = 0x40a00000, gpioBase = 0x40e00000;
        auto* timer = pxaTimrInit(mem, ic, true);
        auto* gpio = pxaGpioInit(mem, ic, 2);
        pxaGpioSetTimer(gpio, timer);
        Write(gpioBase + 0x54, (3u << 18) | (3u << 20)); // CHOUT0/1 on GPIO9/10
        Write(gpioBase + 0x0c, (1u << 9) | (1u << 10));
        Write(timerBase + 0xd8, 0xcc); // timer 10: periodic reset, 1 MHz
        Write(timerBase + 0xdc, 0xcc); // timer 11: periodic reset, 1 MHz
        Write(timerBase + 0x98, 2);
        Write(timerBase + 0x9c, 4);
        Write(timerBase + 0x58, 0);
        Write(timerBase + 0x5c, 0);
        pxaTimrTick(timer, 7); // two 1 MHz ticks
        EXPECT_EQ(Read(gpioBase) & (3u << 9), 1u << 9);
        TimerState target{timer};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        pxaTimrTick(timer, 6); // two more ticks: output 0 flips, output 1 flips
        EXPECT_EQ(Read(gpioBase) & (3u << 9), 1u << 10);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(Read(gpioBase) & (3u << 9), 1u << 9);
        Write(timerBase + 0xd8, 0x8c); // one-shot output remains low
        EXPECT_EQ(Read(gpioBase) & (1u << 9), 0u);
        std::free(gpio);
        std::free(timer);
    }
}  // namespace
