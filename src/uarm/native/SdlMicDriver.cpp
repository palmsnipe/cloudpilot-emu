#include "SdlMicDriver.h"

#include <cstring>
#include <limits>

#include "audio_queue.h"

namespace {
    constexpr int kSampleRate = 44100;

    extern "C" void micCallback(void* userData, uint8_t* stream, int size) {
        reinterpret_cast<SdlMicDriver*>(userData)->CaptureCallback(stream, size);
    }
}  // namespace

SdlMicDriver::SdlMicDriver(AudioQueue* micQueue, size_t queueCapacity)
    : micQueue(micQueue), queueCapacity(queueCapacity) {}

SdlMicDriver::~SdlMicDriver() {
    if (audioDevice) SDL_CloseAudioDevice(audioDevice);
}

bool SdlMicDriver::StartLive(std::string& error) {
    SDL_AudioSpec requested = {.freq = kSampleRate,
                               .format = AUDIO_S16SYS,
                               .channels = 1,
                               .silence = 0,
                               .samples = 512,
                               .padding = 0,
                               .size = 0,
                               .callback = ::micCallback,
                               .userdata = this};
    SDL_AudioSpec actual{};

    audioDevice = SDL_OpenAudioDevice(nullptr, 1, &requested, &actual, 0);
    if (!audioDevice) {
        error = SDL_GetError();
        return false;
    }
    if (actual.freq != requested.freq || actual.format != requested.format ||
        actual.channels != requested.channels) {
        error = "host microphone did not accept 44.1 kHz mono 16-bit input";
        SDL_CloseAudioDevice(audioDevice);
        audioDevice = 0;
        return false;
    }

    SDL_PauseAudioDevice(audioDevice, 0);
    return true;
}

bool SdlMicDriver::LoadWav(const std::string& path, std::string& error) {
    SDL_AudioSpec sourceSpec{};
    uint8_t* sourceData{nullptr};
    uint32_t sourceSize{0};
    if (!SDL_LoadWAV(path.c_str(), &sourceSpec, &sourceData, &sourceSize)) {
        error = SDL_GetError();
        return false;
    }
    if (sourceSize > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
        error = "microphone WAV is too large";
        SDL_FreeWAV(sourceData);
        return false;
    }

    SDL_AudioStream* stream =
        SDL_NewAudioStream(sourceSpec.format, sourceSpec.channels, sourceSpec.freq, AUDIO_S16SYS, 1,
                           kSampleRate);
    if (!stream) {
        error = SDL_GetError();
        SDL_FreeWAV(sourceData);
        return false;
    }

    const bool converted =
        SDL_AudioStreamPut(stream, sourceData, static_cast<int>(sourceSize)) == 0 &&
        SDL_AudioStreamFlush(stream) == 0;
    SDL_FreeWAV(sourceData);
    if (!converted) {
        error = SDL_GetError();
        SDL_FreeAudioStream(stream);
        return false;
    }

    const int convertedSize = SDL_AudioStreamAvailable(stream);
    if (convertedSize <= 0 || convertedSize % static_cast<int>(sizeof(int16_t))) {
        error = "microphone WAV contains no usable samples";
        SDL_FreeAudioStream(stream);
        return false;
    }

    fileSamples.resize(convertedSize / sizeof(int16_t));
    if (SDL_AudioStreamGet(stream, fileSamples.data(), convertedSize) != convertedSize) {
        error = SDL_GetError();
        fileSamples.clear();
        SDL_FreeAudioStream(stream);
        return false;
    }

    SDL_FreeAudioStream(stream);
    return true;
}

void SdlMicDriver::Pump() {
    if (fileSamples.empty()) return;

    size_t pending = audioQueuePendingSamples(micQueue);
    while (pending++ < queueCapacity) {
        if (filePosition == fileSamples.size()) filePosition = 0;
        audioQueuePush(micQueue, static_cast<uint16_t>(fileSamples[filePosition++]));
    }
}

void SdlMicDriver::CaptureCallback(const uint8_t* samples, size_t size) {
    const size_t count = size / sizeof(int16_t);
    for (size_t i = 0; i < count; i++) {
        int16_t sample;
        memcpy(&sample, samples + i * sizeof(sample), sizeof(sample));
        audioQueuePush(micQueue, static_cast<uint16_t>(sample));
    }
}
