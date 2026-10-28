#include <gtest/gtest.h>

#include "palm_wave.h"

#include <vector>

namespace {
    std::vector<uint8_t> mono16Wave() {
        return {'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E',
                'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                0x44, 0xac, 0, 0, 0x88, 0x58, 1, 0, 2, 0, 16, 0,
                'd', 'a', 't', 'a', 4, 0, 0, 0, 0, 0x80, 0xff, 0x7f};
    }

    TEST(PalmWave, DecodesPcmSamplesWithoutChangingThem) {
        const auto data = mono16Wave();
        PalmWave wave;
        ASSERT_TRUE(palmWaveDecode(data.data(), data.size(), wave));
        EXPECT_EQ(wave.sampleRate, 44100u);
        EXPECT_EQ(wave.channels, 1u);
        EXPECT_EQ(wave.samples, (std::vector<int16_t>{-32768, 32767}));
    }

    TEST(PalmWave, RejectsTruncatedAndUnsupportedResources) {
        auto data = mono16Wave();
        PalmWave wave;
        EXPECT_FALSE(palmWaveDecode(data.data(), data.size() - 1, wave));
        data[20] = 3;  // IEEE float rather than PCM
        EXPECT_FALSE(palmWaveDecode(data.data(), data.size(), wave));
        data = mono16Wave();
        data[40] = 3;  // PCM data ends in half a sample
        EXPECT_FALSE(palmWaveDecode(data.data(), data.size(), wave));
    }

    TEST(PalmWave, HandlesOddSizedChunksAndUnsignedEightBitPcm) {
        const std::vector<uint8_t> data = {
            'R', 'I', 'F', 'F', 50, 0, 0, 0, 'W', 'A', 'V', 'E',
            'J', 'U', 'N', 'K', 1, 0, 0, 0, 0x55, 0,
            'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
            0x22, 0x56, 0, 0, 0x22, 0x56, 0, 0, 1, 0, 8, 0,
            'd', 'a', 't', 'a', 3, 0, 0, 0, 0, 128, 255, 0};
        PalmWave wave;
        ASSERT_TRUE(palmWaveDecode(data.data(), data.size(), wave));
        EXPECT_EQ(wave.sampleRate, 22050u);
        EXPECT_EQ(wave.samples, (std::vector<int16_t>{-32768, 0, 32512}));
    }
}  // namespace
