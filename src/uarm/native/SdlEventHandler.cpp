#include "SdlEventHandler.h"

#include <SDL.h>

#include "keys.h"
#include "syscall_dispatch.h"

namespace {
    enum KeyId mapKey(SDL_Keycode keysym) {
        switch (keysym) {
            case SDLK_F1:
                return keyIdHard1;

            case SDLK_F2:
                return keyIdHard2;

            case SDLK_F3:
                return keyIdHard3;

            case SDLK_F4:
                return keyIdHard4;

            case SDLK_LEFT:
                return keyIdLeft;

            case SDLK_RIGHT:
                return keyIdRight;

            case SDLK_UP:
                return keyIdUp;

            case SDLK_DOWN:
                return keyIdDown;

            case SDLK_RETURN:
                return keyIdSelect;

            case SDLK_ESCAPE:
                return keyIdPower;

            default:
                return keyInvalid;
        }
    }

    uint16_t mapKeyboardNavigationKey(SDL_Keycode keysym) {
        switch (keysym) {
            case SDLK_LEFT:
                return 0x001c;
            case SDLK_RIGHT:
                return 0x001d;
            case SDLK_UP:
                return 0x001e;
            case SDLK_DOWN:
                return 0x001f;
            case SDLK_RETURN:
                return '\n';
            default:
                return 0;
        }
    }
}  // namespace

SdlEventHandler::SdlEventHandler(struct SoC* soc, int scale,
                                 DeviceDisplayConfiguration& deviceDisplayConfiguration,
                                 Rotation rotation)
    : soc(soc), scale(scale), rotation(rotation) {
    width = deviceDisplayConfiguration.width;
    height = deviceDisplayConfiguration.height + deviceDisplayConfiguration.graffitiHeight;
}

void SdlEventHandler::HandleEvents() {
    SDL_Event event;

    while (SDL_PollEvent(&event)) {
        switch (event.type) {
            case SDL_QUIT:
                quitRequested = true;
                break;

            case SDL_MOUSEBUTTONDOWN:
                if (event.button.button != SDL_BUTTON_LEFT) break;
                penDown = true;
                socPenDown(soc, RotateX(event.button.x, event.button.y) / scale,
                           RotateY(event.button.x, event.button.y) / scale);

                break;

            case SDL_MOUSEBUTTONUP:
                if (event.button.button != SDL_BUTTON_LEFT) break;
                penDown = false;
                socPenUp(soc);

                break;

            case SDL_MOUSEMOTION:
                if (!penDown) break;

                socPenDown(soc, RotateX(event.motion.x, event.motion.y) / scale,
                           RotateY(event.motion.x, event.motion.y) / scale);

                break;

            case SDL_TEXTINPUT:
                HandleTextInput(event.text.text);
                break;

            case SDL_KEYDOWN: {
                if (event.key.keysym.sym == SDLK_BACKSPACE) {
                    QueueKey(0x08);
                    break;
                }
                if (event.key.keysym.sym == SDLK_TAB) {
                    QueueKey(0x09);
                    break;
                }
                if (socGetDeviceType(soc) == deviceTypeZire72 ||
                    socGetDeviceType(soc) == deviceTypeTX) {
                    const uint16_t navigationKey =
                        mapKeyboardNavigationKey(event.key.keysym.sym);
                    if (navigationKey) {
                        QueueKey(navigationKey);
                        break;
                    }
                }

                enum KeyId key = mapKey(event.key.keysym.sym);
                if (key) socKeyDown(soc, key);
                break;
            }

            case SDL_KEYUP: {
                if ((socGetDeviceType(soc) == deviceTypeZire72 ||
                     socGetDeviceType(soc) == deviceTypeTX) &&
                    mapKeyboardNavigationKey(event.key.keysym.sym))
                    break;
                enum KeyId key = mapKey(event.key.keysym.sym);
                if (key) socKeyUp(soc, key);
                break;
            }

            case SDL_WINDOWEVENT_EXPOSED:
                redrawRequested = true;
                break;

            case SDL_DROPFILE:
                droppedFile = event.drop.file;
                SDL_free(event.drop.file);
                break;
        }
    }

    ProcessPendingKey();
}

void SdlEventHandler::HandleTextInput(const char* text) {
    while (*text) {
        const uint8_t first = static_cast<uint8_t>(*text);
        uint16_t key = 0;

        if ((first & 0x80) == 0) {
            key = first;
            ++text;
        } else if ((first & 0xe0) == 0xc0 &&
                   (static_cast<uint8_t>(text[1]) & 0xc0) == 0x80) {
            key = static_cast<uint16_t>(((first & 0x1f) << 6) |
                                        (static_cast<uint8_t>(text[1]) & 0x3f));
            text += 2;
        } else {
            do {
                ++text;
            } while ((static_cast<uint8_t>(*text) & 0xc0) == 0x80);
        }

        if (key > 0 && key <= 0xff) QueueKey(key);
    }
}

void SdlEventHandler::QueueKey(uint16_t key) { pendingKeys.push_back(key); }

void SdlEventHandler::ProcessPendingKey() {
    if (pendingKeys.empty() || socPenInputPending(soc)) return;

    SyscallDispatch* sd = socGetSyscallDispatch(soc);
    if (syscallDispatchEnqueueKey(sd, pendingKeys.front())) pendingKeys.pop_front();
}

bool SdlEventHandler::RedrawRequested() const { return redrawRequested; }

bool SdlEventHandler::QuitRequested() const { return quitRequested; }

void SdlEventHandler::ClearRedrawRequested() { redrawRequested = false; }

std::optional<std::string> SdlEventHandler::TakeDroppedFile() {
    std::optional<std::string> result;
    result.swap(droppedFile);
    return result;
}

void SdlEventHandler::SetRotation(Rotation rotation) { this->rotation = rotation; }

int SdlEventHandler::RotateX(int x, int y) {
    switch (rotation) {
        case Rotation::landscape_90:
            return scale * width - 1 - y;

        case Rotation::portrait_180:
            return scale * width - 1 - x;

        case Rotation::landscape_270:
            return y;

        default:
            return x;
    }
}

int SdlEventHandler::RotateY(int x, int y) {
    switch (rotation) {
        case Rotation::landscape_90:
            return x;

        case Rotation::portrait_180:
            return scale * height - 1 - y;

        case Rotation::landscape_270:
            return scale * height - 1 - x;

        default:
            return y;
    }
}
