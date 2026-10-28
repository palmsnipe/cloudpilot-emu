#ifndef _PALM_WAVE_H_
#define _PALM_WAVE_H_

#include <cstddef>
#include <cstdint>
#include <vector>

// PCM decoded from a Palm OS 'wave' resource. Samples are interleaved.
struct PalmWave {
    uint32_t sampleRate{0};
    uint16_t channels{0};
    std::vector<int16_t> samples;
};

constexpr size_t PALM_WAVE_MAX_BYTES = 4 * 1024 * 1024;

bool palmWaveDecode(const uint8_t* data, size_t size, PalmWave& wave);

#endif
