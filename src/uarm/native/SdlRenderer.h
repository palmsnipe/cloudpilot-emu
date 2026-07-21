#ifndef _SDL_REDERER_
#define _SDL_REDERER_

#include <SDL.h>

#include <cstdint>
#include <vector>

#include "Rotation.h"
#include "SoC.h"
#include "device.h"

class SdlRenderer {
   public:
    SdlRenderer(SDL_Window* window, SoC* soc, int scale, Rotation rotation);
    ~SdlRenderer();

    void Draw(bool forceRedraw);
    bool SaveScreenshot(const char* path);

   private:
    void DrawSilkscreen();

   private:
    SDL_Window* window{nullptr};
    SDL_Renderer* renderer{nullptr};

    SDL_Texture* frameTexture{nullptr};
    SDL_Texture* silkscreenTexture{nullptr};

    bool frameTextureValid{false};
    bool lcdEnabled{true};
    std::vector<uint32_t> lastFrame;

    SoC* soc{nullptr};

    const int scale;
    Rotation rotation;
    DeviceDisplayConfiguration displayConfiguration;

   private:
    SdlRenderer();
    SdlRenderer(const SdlRenderer&);
    SdlRenderer(SdlRenderer&&);
    SdlRenderer& operator=(const SdlRenderer&);
    SdlRenderer& operator=(SdlRenderer&&);
};

#endif  // _SDL_REDERER_
