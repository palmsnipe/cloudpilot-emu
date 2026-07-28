#include "system_state.h"

#include <cstdlib>
#include <cstring>
#include <iostream>

#include "cputil.h"
#include "savestate/savestateAll.h"

#define SAVESTATE_VERSION 1

struct SystemState {
    bool uiInitialized;
    uint32_t osVersion;
    uint16_t orientation;

    template <typename T>
    void DoSaveLoad(T& chunkHelper, uint32_t version);
};

SystemState* createSystemState() {
    SystemState* systemState = static_cast<SystemState*>(malloc(sizeof(SystemState)));
    memset(systemState, 0, sizeof(SystemState));

    systemState->osVersion = SYSTEM_STATE_OS_VERSION_UNDEFINED;
    systemState->orientation = SYSTEM_STATE_ORIENTATION_PORTRAIT;

    return systemState;
}

bool systemStateIsUiInitialized(struct SystemState* state) { return state->uiInitialized; }

void systemStateSetUiInitialized(struct SystemState* state, bool uiInitialized) {
    state->uiInitialized = uiInitialized;
}

uint32_t systemStateGetOsVersion(struct SystemState* state) { return state->osVersion; }

void systemStateSetOsVersion(struct SystemState* state, uint32_t osVersion) {
    state->osVersion = osVersion;
}

uint16_t systemStateGetOrientation(struct SystemState* state) { return state->orientation; }

void systemStateSetOrientation(struct SystemState* state, uint16_t orientation) {
    state->orientation = orientation;
}

template <typename T>
void systemStateSave(SystemState* state, T& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::systemState, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    state->DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void systemStateLoad(SystemState* state, T& loader) {
    uint32_t gotVersion;
    auto chunk =
        loader.GetChunk(ChunkType::systemState, SAVESTATE_VERSION, "system state", gotVersion);
    if (!chunk) {
        state->uiInitialized = true;
        state->osVersion = SYSTEM_STATE_OS_VERSION_UNDEFINED;
        state->orientation = SYSTEM_STATE_ORIENTATION_PORTRAIT;
    } else {
        LoadChunkHelper helper(*chunk);
        state->DoSaveLoad(helper, gotVersion);
    }
}

template <typename T>
void SystemState::DoSaveLoad(T& chunkHelper, uint32_t version) {
    chunkHelper.DoBool(uiInitialized).Do32(osVersion);
    if (version > 0) chunkHelper.Do16(orientation);
}

template void systemStateSave<Savestate<ChunkType>>(SystemState* state,
                                                    Savestate<ChunkType>& savestate);
template void systemStateSave<SavestateProbe<ChunkType>>(SystemState* state,
                                                         SavestateProbe<ChunkType>& savestate);
template void systemStateLoad<SavestateLoader<ChunkType>>(SystemState* state,
                                                          SavestateLoader<ChunkType>& loader);
