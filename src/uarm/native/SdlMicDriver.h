#ifndef _SDL_MIC_DRIVER_H_
#define _SDL_MIC_DRIVER_H_

#include <SDL.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct AudioQueue;

class SdlMicDriver {
   public:
    SdlMicDriver(AudioQueue* micQueue, size_t queueCapacity);
    ~SdlMicDriver();

    bool StartLive(std::string& error);
    bool LoadWav(const std::string& path, std::string& error);
    void Pump();

    void CaptureCallback(const uint8_t* samples, size_t size);

   private:
    AudioQueue* micQueue;
    size_t queueCapacity;
    SDL_AudioDeviceID audioDevice{0};
    std::vector<int16_t> fileSamples;
    size_t filePosition{0};
};

#endif  // _SDL_MIC_DRIVER_H_
