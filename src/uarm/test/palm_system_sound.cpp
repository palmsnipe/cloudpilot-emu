#include <gtest/gtest.h>

#include "ac97dev_WM9712L.h"
#include "audio_queue.h"
#include "mem.h"
#include "pxa_AC97.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"

#include <array>
#include <cstdlib>

namespace {
    struct CodecState {
        WM9712L* codec;

        template <typename T>
        void Save(T& state) { wm9712Lsave(codec, state); }
        void Load(SavestateLoader<ChunkType>& loader) { wm9712Load(codec, loader); }
    };

    class PalmSystemSoundTest : public ::testing::Test {
       protected:
        ArmMem* mem = memInit();
        PxaIc* ic = pxaIcInit(nullptr, mem, nullptr, 1);
        PxaDma* dma = pxaDmaInit(mem, {}, ic);
        PxaAC97* ac97 = pxaAC97Init(mem, ic, dma);
        WM9712L* codec = wm9712LInit(ac97, nullptr, -1);
        AudioQueue* audio = audioQueueCreate(1024);

        void SetUp() override { wm9712LsetAudioQueue(codec, audio); }

        uint32_t NextSample() {
            wm9712Lperiodic(codec);
            uint32_t sample = 0;
            EXPECT_EQ(audioQueuePopChunk(audio, &sample, 1), 1u);
            return sample;
        }
    };

    TEST_F(PalmSystemSoundTest, ClickHasBothPolaritiesAndEnds) {
        wm9712LplaySystemSound(codec, 7, 64);
        bool positive = false, negative = false;
        for (int i = 0; i < 44100 * 9 / 1000; ++i) {
            uint32_t sample = NextSample();
            const int16_t left = static_cast<int16_t>(sample);
            EXPECT_EQ(left, static_cast<int16_t>(sample >> 16));
            positive |= left == 6000;
            negative |= left == -6000;
        }
        EXPECT_TRUE(positive);
        EXPECT_TRUE(negative);
        EXPECT_EQ(NextSample(), 0u);
    }

    TEST_F(PalmSystemSoundTest, MixesWithPcmAndClipsInsteadOfWrapping) {
        wm9712LplaySystemSound(codec, 7, 64);
        uint32_t pcm = 0x8ad07530;  // right -30000, left 30000
        ASSERT_TRUE(memAccess(mem, 0x40500040, 4, true, &pcm));
        const uint32_t result = NextSample();
        EXPECT_EQ(static_cast<int16_t>(result), 32767);
        EXPECT_EQ(static_cast<int16_t>(result >> 16), -24000);
    }

    TEST_F(PalmSystemSoundTest, VolumeScalesAndMuteProducesNoTone) {
        wm9712LplaySystemSound(codec, 7, 0);
        EXPECT_EQ(NextSample(), 0u);
        wm9712LplaySystemSound(codec, 7, 16);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 1500);
        wm9712LplaySystemSound(codec, 7, 32);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 3000);
        wm9712LplaySystemSound(codec, 7, 64);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 6000);
    }

    TEST_F(PalmSystemSoundTest, ClicksDoNotInterruptAnAlarm) {
        wm9712LplaySystemSound(codec, 5, 32);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 3000);
        wm9712LplaySystemSound(codec, 7, 64);
        // 2400 Hz changes sign on the tenth sample; a 200 Hz click would not.
        for (int i = 1; i < 9; ++i) EXPECT_EQ(static_cast<int16_t>(NextSample()), 3000);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), -3000);
    }

    TEST_F(PalmSystemSoundTest, StoppingSoundDiscardsTheRemainingTone) {
        wm9712LplaySystemSound(codec, 5, 64);
        EXPECT_NE(NextSample(), 0u);
        wm9712LstopSystemSound(codec);
        EXPECT_EQ(NextSample(), 0u);
    }

    TEST_F(PalmSystemSoundTest, SavestateContinuesTheCurrentAlarm) {
        wm9712LplaySystemSound(codec, 5, 32);
        for (int i = 0; i < 17; ++i) NextSample();
        CodecState target{codec};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        std::array<uint32_t, 20> expected{};
        for (auto& sample : expected) sample = NextSample();
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        for (const auto sample : expected) EXPECT_EQ(NextSample(), sample);
    }

    TEST_F(PalmSystemSoundTest, SimpleSoundUsesRequestedVolumeAndDuration) {
        wm9712LplaySimpleSound(codec, 440, 16, 10);
        for (int i = 0; i < 441; ++i)
            EXPECT_EQ(std::abs(static_cast<int16_t>(NextSample())), 1500);
        EXPECT_EQ(NextSample(), 0u);

        wm9712LplaySimpleSound(codec, 440, 64, -1);
        for (int i = 0; i < 5000; ++i) EXPECT_NE(NextSample(), 0u);
        wm9712LstopSimpleSound(codec);
        EXPECT_EQ(NextSample(), 0u);
    }

    TEST_F(PalmSystemSoundTest, SimpleSoundsReplaceTheirPredecessors) {
        wm9712LplaySimpleSound(codec, 440, 64, -1);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 6000);
        wm9712LplaySimpleSound(codec, 880, 16, -1);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 1500);
        wm9712LplaySimpleSound(codec, 880, 0, -1);
        EXPECT_EQ(NextSample(), 0u);
    }

    TEST_F(PalmSystemSoundTest, SimpleSoundMixesWithSystemAlarmIndependently) {
        wm9712LplaySystemSound(codec, 5, 32);
        wm9712LplaySimpleSound(codec, 440, 16, -1);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 4500);
        wm9712LstopSimpleSound(codec);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 3000);
    }

    TEST_F(PalmSystemSoundTest, SavestateContinuesAnIndefiniteSimpleSound) {
        wm9712LplaySimpleSound(codec, 440, 32, -1);
        for (int i = 0; i < 17; ++i) NextSample();
        CodecState target{codec};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        std::array<uint32_t, 20> expected{};
        for (auto& sample : expected) sample = NextSample();
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        for (const auto sample : expected) EXPECT_EQ(NextSample(), sample);
    }

    TEST_F(PalmSystemSoundTest, WaveUsesOriginalSamplesAndVolume) {
        const int16_t samples[] = {1000, -2000, 3000};
        ASSERT_TRUE(wm9712LplaySystemWave(codec, 7, 64, samples, 3, 44100, 1));
        for (const int16_t expected : samples) {
            const uint32_t sample = NextSample();
            EXPECT_EQ(static_cast<int16_t>(sample), expected);
            EXPECT_EQ(static_cast<int16_t>(sample >> 16), expected);
        }
        EXPECT_EQ(NextSample(), 0u);
        ASSERT_TRUE(wm9712LplaySystemWave(codec, 7, 16, samples, 3, 44100, 1));
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 250);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), -500);
    }

    TEST_F(PalmSystemSoundTest, WaveResamplesAndPreservesStereoChannels) {
        const int16_t samples[] = {1000, -1000, 3000, -3000};
        ASSERT_TRUE(wm9712LplaySystemWave(codec, 1, 64, samples, 4, 22050, 2));
        for (const int16_t expected : {1000, 2000, 3000, 3000}) {
            const uint32_t sample = NextSample();
            EXPECT_EQ(static_cast<int16_t>(sample), expected);
            EXPECT_EQ(static_cast<int16_t>(sample >> 16), -expected);
        }
        EXPECT_EQ(NextSample(), 0u);
    }

    TEST_F(PalmSystemSoundTest, WaveMixesWithPcmAndClips) {
        const int16_t samples[] = {10000};
        ASSERT_TRUE(wm9712LplaySystemWave(codec, 1, 64, samples, 1, 44100, 1));
        uint32_t pcm = 0x8ad07530;  // right -30000, left 30000
        ASSERT_TRUE(memAccess(mem, 0x40500040, 4, true, &pcm));
        const uint32_t result = NextSample();
        EXPECT_EQ(static_cast<int16_t>(result), 32767);
        EXPECT_EQ(static_cast<int16_t>(result >> 16), -20000);
    }

    TEST_F(PalmSystemSoundTest, ClickDoesNotInterruptAlarmWave) {
        const int16_t samples[] = {1000, 2000, 3000};
        ASSERT_TRUE(wm9712LplaySystemWave(codec, 5, 64, samples, 3, 44100, 1));
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 1000);
        wm9712LplaySystemSound(codec, 7, 64);
        EXPECT_EQ(static_cast<int16_t>(NextSample()), 2000);
    }

    TEST_F(PalmSystemSoundTest, SavestateContinuesWaveAtTheSameSample) {
        const int16_t samples[] = {1000, 2000, -3000, 4000};
        ASSERT_TRUE(wm9712LplaySystemWave(codec, 4, 32, samples, 4, 22050, 1));
        for (int i = 0; i < 3; ++i) NextSample();
        CodecState target{codec};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        std::array<uint32_t, 6> expected{};
        for (auto& sample : expected) sample = NextSample();
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        for (const auto sample : expected) EXPECT_EQ(NextSample(), sample);
    }

    TEST_F(PalmSystemSoundTest, AlarmHasThreePulsesAndFinishes) {
        wm9712LplaySystemSound(codec, 5, 64);
        constexpr int sampleRate = 44100;
        for (int i = 0; i < sampleRate * 1860 / 1000; ++i) {
            const int16_t sample = static_cast<int16_t>(NextSample());
            const int ms = i * 1000 / sampleRate;
            const bool gap = (ms >= 100 && ms < 110) || (ms >= 510 && ms < 670) ||
                             (ms >= 770 && ms < 780) || (ms >= 1180 && ms < 1340) ||
                             (ms >= 1440 && ms < 1450) || ms >= 1850;
            if (gap) EXPECT_EQ(sample, 0);
            else EXPECT_NE(sample, 0);
        }
        EXPECT_EQ(NextSample(), 0u);
    }
}  // namespace
