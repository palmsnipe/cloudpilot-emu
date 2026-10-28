#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "rom_info5.h"
#include "session/session_file5.h"

namespace {
    void put32(std::vector<uint8_t>& data, size_t offset, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) data[offset + i] = value >> (8 * i);
    }

    TEST(RomInfo5, RecognizesTxBootRomAndRequiresNand) {
        std::vector<uint8_t> rom(16ul << 20, 0xff);
        for (size_t i = 0; i < 32; i += 4) put32(rom, i, 0xe59ff018);
        const uint32_t targets[] = {0x60, 0x6c, 0x14, 0x6c, 0x6c, 0x54, 0x18, 0x1c};
        for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) put32(rom, 32 + 4 * i, targets[i]);
        memcpy(rom.data() + 100, "PalmCard", 8);
        memcpy(rom.data() + 200, "palmOne Inc.", 12);
        RomInfo5 info(rom.data(), rom.size());
        ASSERT_TRUE(info.IsValid());
        EXPECT_EQ(info.GetDeviceType(), deviceTypeTX);
        EXPECT_EQ(info.GetRecommendedRamSize(), 32ul << 20);
        EXPECT_TRUE(info.NeedsNand());
        EXPECT_FALSE(info.NeedsNandPatch());

        rom[0] ^= 1;
        EXPECT_FALSE(RomInfo5(rom.data(), rom.size()).IsValid());
        rom[0] ^= 1;
        rom[36] ^= 1;
        EXPECT_FALSE(RomInfo5(rom.data(), rom.size()).IsValid());
        rom[36] ^= 1;
        rom[100] = 0;
        EXPECT_FALSE(RomInfo5(rom.data(), rom.size()).IsValid());
        EXPECT_FALSE(RomInfo5(rom.data(), rom.size() - 1).IsValid());
    }

    TEST(RomInfo5, MigratesLegacyPvSessionWithoutReclassifyingZire) {
        std::vector<uint8_t> rom(32768, 0);
        put32(rom, 8, 0xfeedbeef);
        memcpy(rom.data() + 0x10, "PalmCard", 8);
        put32(rom, 0x80, 0x50616c6d);  // Palm
        put32(rom, 0x84, 0x50765076);  // PvPv
        SessionFile5 legacy;
        legacy.SetDeviceType(deviceTypeZire72).SetDisplayMode(6).SetNor(rom.size(), rom.data());
        ASSERT_TRUE(legacy.Serialize());
        SessionFile5 restored;
        ASSERT_TRUE(restored.Deserialize(legacy.GetSerializedSessionSize(), legacy.GetSerializedSession()));
        EXPECT_EQ(restored.GetDeviceType(), deviceTypePV);

        put32(rom, 0x84, 0x615a3732);  // aZ72
        SessionFile5 zire;
        zire.SetDeviceType(deviceTypeZire72).SetDisplayMode(5).SetNor(rom.size(), rom.data());
        ASSERT_TRUE(zire.Serialize());
        SessionFile5 zireRestored;
        ASSERT_TRUE(zireRestored.Deserialize(zire.GetSerializedSessionSize(), zire.GetSerializedSession()));
        EXPECT_EQ(zireRestored.GetDeviceType(), deviceTypeZire72);
    }
}
