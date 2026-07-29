#include "vSD.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace {

    bool ReadSector(uint32_t, void*) { return true; }
    bool WriteSector(uint32_t, const void*) { return true; }
    VSD* card = nullptr;

    class VsdTest : public ::testing::Test {
       protected:
        void SetUp() override {
            if (card)
                vsdReset(card, 8 * 1024 * 1024);
            else
                card = vsdInit(ReadSector, WriteSector, 8 * 1024 * 1024);
            ASSERT_NE(card, nullptr);

            std::array<uint8_t, 17> reply{};
            EXPECT_EQ(vsdCommand(card, 0, 0, reply.data()), SdReplyNone);

            for (unsigned attempt = 0; attempt < 21; attempt++) {
                EXPECT_EQ(vsdCommand(card, 55, 0, reply.data()), SdReply48bits);
                EXPECT_EQ(vsdCommand(card, 41, 0x40ff8000, reply.data()), SdReply48bits);
            }

            EXPECT_EQ(vsdCommand(card, 2, 0, reply.data()), SdReply136bits);
            EXPECT_EQ(vsdCommand(card, 3, 0, reply.data()), SdReply48bits);
            EXPECT_EQ(vsdCommand(card, 7, 3u << 16, reply.data()), SdReply48bitsAndBusy);
        }

        std::array<uint8_t, 64> Switch(uint32_t argument) {
            std::array<uint8_t, 17> reply{};
            std::array<uint8_t, 64> status{};

            EXPECT_EQ(vsdCommand(card, 6, argument, reply.data()), SdReply48bits);
            EXPECT_EQ(vsdDataXferBlockFromCard(card, status.data(), status.size()), SdDataOk);

            return status;
        }
    };

    TEST_F(VsdTest, CheckReportsSupportedFunctionsWithoutSwitching) {
        const auto status = Switch(0x00fffff1);

        EXPECT_EQ(status[0], 0x00);
        EXPECT_EQ(status[1], 0xc8);
        for (unsigned offset = 2; offset < 12; offset += 2) {
            EXPECT_EQ(status[offset], 0x00);
            EXPECT_EQ(status[offset + 1], 0x01);
        }
        EXPECT_EQ(status[12], 0x00);
        EXPECT_EQ(status[13], 0x03);
        EXPECT_EQ(status[16] & 0x0f, 0x01);

        const auto unchanged = Switch(0x00ffffff);
        EXPECT_EQ(unchanged[16] & 0x0f, 0x00);
    }

    TEST_F(VsdTest, SetChangesTheSelectedAccessMode) {
        const auto switched = Switch(0x80fffff1);
        EXPECT_EQ(switched[16] & 0x0f, 0x01);

        const auto current = Switch(0x00ffffff);
        EXPECT_EQ(current[16] & 0x0f, 0x01);
    }

    TEST_F(VsdTest, UnsupportedFunctionIsReportedWithoutChangingTheCard) {
        const auto unsupported = Switch(0x00fffff2);
        EXPECT_EQ(unsupported[0], 0x00);
        EXPECT_EQ(unsupported[1], 0x00);
        EXPECT_EQ(unsupported[16] & 0x0f, 0x0f);

        const auto current = Switch(0x00ffffff);
        EXPECT_EQ(current[16] & 0x0f, 0x00);
    }

}  // namespace
