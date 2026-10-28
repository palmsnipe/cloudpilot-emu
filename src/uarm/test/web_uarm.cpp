#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "web/uarm.h"

namespace {
    void put32(std::vector<uint8_t>& data, size_t offset, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) data[offset + i] = value >> (8 * i);
    }

    std::vector<uint8_t> txRom() {
        std::vector<uint8_t> rom(16ul << 20, 0xff);
        for (size_t i = 0; i < 32; i += 4) put32(rom, i, 0xe59ff018);
        const uint32_t targets[] = {0x60, 0x6c, 0x14, 0x6c, 0x6c, 0x54, 0x18, 0x1c};
        for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i)
            put32(rom, 32 + 4 * i, targets[i]);
        memcpy(rom.data() + 100, "PalmCard", 8);
        memcpy(rom.data() + 200, "palmOne Inc.", 12);
        return rom;
    }

    TEST(WebUarm, BlankTxNandRemainsValidAfterLaunch) {
        auto rom = txRom();
        Uarm uarm;
        uarm.SetDeviceType(deviceTypeTX);
        ASSERT_TRUE(uarm.Launch(rom.size(), rom.data()));
        ASSERT_EQ(uarm.GetNandDataSize(), 2112ul * 64 * 1024);
        auto* nand = static_cast<const uint8_t*>(uarm.GetNandData());
        ASSERT_NE(nand, nullptr);
        EXPECT_EQ(nand[0], 0xff);
        EXPECT_EQ(nand[uarm.GetNandDataSize() - 1], 0xff);
    }

    TEST(WebUarm, RejectsMismatchedDeviceAndNand) {
        auto rom = txRom();
        Uarm wrongDevice;
        wrongDevice.SetDeviceType(deviceTypeZire72);
        EXPECT_FALSE(wrongDevice.Launch(rom.size(), rom.data()));

        uint8_t wrongNand[4]{};
        Uarm wrongSize;
        wrongSize.SetDeviceType(deviceTypeTX).SetNand(sizeof(wrongNand), wrongNand);
        EXPECT_FALSE(wrongSize.Launch(rom.size(), rom.data()));
    }
}  // namespace
