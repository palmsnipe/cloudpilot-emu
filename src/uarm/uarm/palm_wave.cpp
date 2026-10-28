#include "palm_wave.h"

#include <cstring>
#include <utility>

namespace {
    uint16_t read16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

    uint32_t read32(const uint8_t* p) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    }
}  // namespace

bool palmWaveDecode(const uint8_t* data, size_t size, PalmWave& wave) {
    if (!data || size < 12 || size > PALM_WAVE_MAX_BYTES ||
        memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
        return false;

    const uint32_t riffLength = read32(data + 4);
    if (riffLength < 4 || riffLength > size - 8) return false;
    const size_t end = static_cast<size_t>(riffLength) + 8;
    const uint8_t* format = nullptr;
    const uint8_t* pcm = nullptr;
    size_t pcmSize = 0;
    for (size_t offset = 12; offset < end;) {
        if (end - offset < 8) return false;
        const uint32_t length = read32(data + offset + 4);
        offset += 8;
        if (length > end - offset) return false;
        if (!memcmp(data + offset - 8, "fmt ", 4)) {
            if (length < 16) return false;
            format = data + offset;
        } else if (!memcmp(data + offset - 8, "data", 4)) {
            pcm = data + offset;
            pcmSize = length;
        }
        offset += length;
        if (length & 1) {
            if (offset == end) return false;
            ++offset;
        }
    }
    if (!format || !pcm || read16(format) != 1) return false;

    const uint16_t channels = read16(format + 2);
    const uint32_t sampleRate = read32(format + 4);
    const uint16_t blockAlign = read16(format + 12);
    const uint16_t bits = read16(format + 14);
    if ((channels != 1 && channels != 2) || sampleRate < 1000 || sampleRate > 192000 ||
        (bits != 8 && bits != 16) || blockAlign != channels * (bits / 8) || !pcmSize ||
        pcmSize % blockAlign)
        return false;

    PalmWave decoded;
    decoded.channels = channels;
    decoded.sampleRate = sampleRate;
    decoded.samples.reserve(pcmSize / (bits / 8));
    if (bits == 8) {
        for (size_t i = 0; i < pcmSize; ++i)
            decoded.samples.push_back(static_cast<int16_t>((static_cast<int>(pcm[i]) - 128) * 256));
    } else {
        for (size_t i = 0; i < pcmSize; i += 2)
            decoded.samples.push_back(static_cast<int16_t>(read16(pcm + i)));
    }
    wave = std::move(decoded);
    return true;
}
