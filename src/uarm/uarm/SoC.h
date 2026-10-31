#ifndef _SOC_H_
#define _SOC_H_

#include <memory.h>

#include <cstdint>

#include "buffer.h"
#include "device_configuration.h"
#include "device_type5.h"
#include "keys.h"
#include "memory_buffer.h"
#include "queue.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/Savestate.h"
#include "sdcard.h"

struct ArmRam;
struct ArmRom;
struct ArmMem;
struct NAND;
struct ArmCpu;
struct SystemState;
struct SyscallDispatch;
struct PacePatch;
struct PatchDispatch;
struct AudioQueue;
struct PatchContext;

class SoC {
   public:
    virtual void Reset();

    virtual uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) = 0;
    virtual bool RunToPaceSyscall(uint16_t syscall, uint64_t maxCycles,
                                  uint64_t cyclesPerSecond) = 0;
    virtual bool ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) = 0;

    uint64_t GetInjectedTimeNsec() { return injectedTimeNsec; }
    void ResetInjectedTimeNsec() { injectedTimeNsec = 0; }

    void KeyDown(enum KeyId key);
    void KeyUp(enum KeyId key);
    void PenDown(int x, int y);
    void PenUp();
    bool PenInputPending();

    void SetFramebufferDirty(uint32_t pa = 0, uint32_t size = ~0u);
    bool SetFramebuffer(uint32_t start, uint32_t size);
    void ClearFramebufferDirty();

    void Sleep();
    void Wakeup(uint8_t wakeupSource);
    void WakeupFromInterrupt(uint8_t wakeupSource, bool idleWakeEnabled);
    bool IsSleeping() const { return sleeping; }

    void SetAudioQueue(struct AudioQueue *audioQueue);
    void SetPcmOutputEnabled(bool pcmOutputEnabled);
    void SetPcmSuspended(bool pcmSuspended);
    void SetPcmInputEnabled(bool pcmInputEnabled);
    void SetMicQueue(struct AudioQueue *micQueue);

    Buffer GetRomData();

    struct Buffer GetNandData();
    struct Buffer GetNandDirtyPages();
    bool IsNandDirty();
    void SetNandDirty(bool isDirty);

    Buffer GetMemoryData();
    Buffer GetMemoryDirtyPages();

    virtual bool Save() = 0;
    virtual bool Load(size_t savestateSize, void *savestateData) = 0;
    struct Buffer GetSavestate();

    void SdInsert();
    bool SdRemount();
    void SdEject();
    bool SdInserted() { return cardInserted; }

    virtual void DumpMMU() = 0;

    struct ArmCpu *GetCpu() { return cpu; }
    struct SyscallDispatch *GetSyscallDispatch() { return syscallDispatch; };
    uint32_t GetRamSize() { return ramSize; };
    struct NAND *GetNand() { return nand; };
    struct SystemState *GetSystemState() { return systemState; };

    virtual void JamKey(enum KeyId key, uint32_t durationMsec) = 0;

    bool IsPacePatched();
    virtual uint64_t GetTime() = 0;

    // Actual SoC needs to implement those, the other virtuals are taken
    // care of in soc_generic.h
    virtual uint32_t *GetPendingFrame(uint32_t &firstDirtyLine, uint32_t &lastDirtyLine) = 0;
    virtual uint32_t *GetCurrentFrame() = 0;
    virtual void ResetPendingFrame() = 0;
    virtual DeviceType5 GetDeviceType() = 0;
    virtual DisplayMode GetDisplayMode() = 0;
    virtual void SuspendTimerInterrupts(bool suspendInterrupts) = 0;
    virtual bool LcdEnabled() = 0;

    // Optional hooks for devices with additional features (Zire 72 / TX).
    virtual bool SetCameraImage(const uint8_t *pixels, uint32_t width, uint32_t height,
                                uint32_t pitch) {
        return false;
    }
    virtual void SyncOrientation() {}
    virtual uint32_t PlaySystemSound(uint16_t soundId) { return 0; }
    virtual void PlaySimpleSound(uint32_t frequency, uint16_t amplitude, int32_t durationMs) {}
    virtual void StopSimpleSound() {}
    virtual bool PatchPaceFromRam() { return false; }
    virtual void TryPatchPaceAfterRamWrite(uint32_t address, uint32_t size) {}

   protected:
    // Actual SoC needs to implement those, the other virtuals are taken
    // care of in soc_generic.h
    virtual void OnSetFramebufferDirty() = 0;
    virtual bool OnSleep() = 0;
    virtual bool MayWakeFromInterrupt() { return true; }
    virtual void OnInterruptWhileSleeping(uint8_t) {}
    virtual void OnEnteredSleep() {}
    virtual void OnWakeup() = 0;
    virtual void OnSetAudioQueue(struct AudioQueue *audioQueue) = 0;
    virtual void OnSetPcmOutputEnabled() = 0;
    virtual void OnSetPcmSuspended() = 0;
    virtual void OnSetPcmInputEnabled() {}
    virtual void OnSetMicQueue(struct AudioQueue *micQueue) {}
    virtual void OnSdInsert() = 0;
    virtual void OnSdRemount() = 0;
    virtual void OnSdEject() = 0;
    virtual void OnPenUp() {}
    virtual void OnRamWrite(uint32_t pa, uint32_t size) {}
    virtual void OnWatchdogReset() { Reset(); }
    virtual void OnPendingReset() {}
    virtual uint64_t NextInputEvent() { return UINT64_MAX; }
    virtual bool CpuHeldInReset() { return false; }
    virtual bool CanWake() { return true; }
    virtual void OnPrepareSave(Savestate<ChunkType>&) {}

   protected:
    struct PenEvent {
        bool penDown;
        int x, y;

        static PenEvent PenDown(int x, int y);
        static PenEvent PenUp();
    };

    struct KeyEvent {
        bool keyDown;
        enum KeyId key;

        static KeyEvent KeyDown(enum KeyId key);
        static KeyEvent KeyUp(enum KeyId key);
    };

   protected:
    SoC();

   protected:
    ArmRom *rom{nullptr};
    ArmRam *ram{nullptr};
    ArmCpu *cpu{nullptr};
    ArmMem *mem{nullptr};

    NAND *nand{nullptr};

    SystemState *systemState{nullptr};
    SyscallDispatch *syscallDispatch{nullptr};
    PacePatch *pacePatch{nullptr};
    PatchDispatch *patchDispatch{nullptr};
    PatchContext *patchContext{nullptr};

    MemoryBuffer bufferMemory{};

    std::unique_ptr<Savestate<ChunkType>> savestate;
    std::unique_ptr<Savestate<ChunkType>> powerOnState;

    std::unique_ptr<Queue<PenEvent>> penEventQueue;
    std::unique_ptr<Queue<KeyEvent>> keyEventQueue;
    struct AudioQueue *audioQueue{nullptr};

    bool sleeping{false};
    bool watchdogResetRequested{false};
    bool framebufferDirty{true};
    bool pcmEnabled{false};
    bool pcmSuspended{false};
    bool pcmInputEnabled{false};
    uint64_t injectedTimeNsec{0};

    DisplayConfiguration displayConfiguration{};

    uint64_t eventQueueTicks{0};
    uint64_t eventQueueTicksAtPenUpdate{0};
    uint64_t eventQueueTicksAtPenUp{0};
    int penX{0};
    int penY{0};
    uint32_t heldPhysicalKeys{0};
    KeyId jammedKey{keyInvalid};
    uint64_t releaseJammedKeyAt{0};
    bool penDown{false};
    bool penMovedDuringStroke{false};

    bool cardInserted{false};
    char cardId[SD_CARD_ID_MAX_LEN + 1]{};

    uint32_t ramBase{0};
    uint32_t ramSize{0};

    uint32_t framebufferAccessLowWatermark{0};
    uint32_t framebufferAccessHighWatermark{~0u};

   private:
    SoC(const SoC &) = delete;
    SoC(SoC &&) = delete;
    SoC &operator=(const SoC &) = delete;
    SoC &operator=(SoC &&) = delete;
};

#endif  // _SOC_H_
