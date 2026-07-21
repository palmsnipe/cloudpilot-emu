#ifndef _CLI_UARM_COMMANDS_H_
#define _CLI_UARM_COMMANDS_H_

#include <functional>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "MainLoop.h"
#include "Rotation.h"
#include "SdlAudioDriver.h"
#include "SdlRenderer.h"
#include "SoC.h"

namespace commands {
    struct Context {
        SoC* soc;
        MainLoop& mainLoop;
        SdlAudioDriver& audioDriver;
        SdlRenderer* renderer;
        Rotation rotation;
        std::deque<uint16_t> pendingKeys;
        std::deque<std::pair<int, int>> pendingPenPoints;
        bool penGestureActive{false};
    };

    void Register();
    void ProcessPendingInput(Context& context);
}  // namespace commands

#endif  // _CLI_UARM_COMMANDS_H_
