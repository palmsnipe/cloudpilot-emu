#ifndef _SOC_PXA_H_
#define _SOC_PXA_H_

#include <cstdint>

#include "CPU.h"
#include "device_type5.h"
#include "memory_buffer.h"
#include "soc_generic.h"

struct PxaUart;
struct PxaSsp;
struct PxaGpio;
struct PxaAC97;
struct PxaDma;
struct PxaI2s;
struct PxaI2c;
struct PxaIc;
struct PxaMemCtrlr;
struct PxaPwrClk;
struct PxaPwm;
struct PxaTimr;
struct PxaMmc;
struct PxaRtc;
struct PxaLcd;
struct Pxa270wmmx;
struct Pxa270Udc;
struct PxaCif;
struct PxaImc;
struct PxaKpc;
struct Pxa255dsp;
struct Pxa255Udc;
struct Device;
struct Keypad;
struct VSD;

class SocPXA : public SocGeneric<SocPXA> {
    friend SocGeneric<SocPXA>;

   public:
    static constexpr int MEMORY_SYSTEM_KIND = ARM_MEMORY_SYSTEM_MMU;

   public:
    SocPXA(enum DeviceType5 deviceType, uint32_t ramSize, void *romData, const uint32_t romSize,
           uint8_t *nandContent, size_t nandSize, int gdbPort, uint_fast8_t socRev);

    void Reset() override;
    void SetGpioResetInput(bool asserted);
    void SetPowerFaultInputs(bool batteryAsserted, bool vddAsserted);
    void SetPowerSuppliesStable(bool stable);
    void SetFrequencyChangeActive(bool active);
    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override;
    uint32_t *GetPendingFrame(uint32_t &firstDirtyLine, uint32_t &lastDirtyLine) override;
    uint32_t *GetCurrentFrame() override;
    void ResetPendingFrame() override;
    DeviceType5 GetDeviceType() override;
    DisplayMode GetDisplayMode() override;
    void SuspendTimerInterrupts(bool suspendInterrupts) override;
    bool LcdEnabled() override;

    bool SetCameraImage(const uint8_t *pixels, uint32_t width, uint32_t height,
                        uint32_t pitch) override;
    void SyncOrientation() override;
    uint32_t PlaySystemSound(uint16_t soundId) override;
    void PlaySimpleSound(uint32_t frequency, uint16_t amplitude, int32_t durationMs) override;
    void StopSimpleSound() override;
    bool PatchPaceFromRam() override;
    void TryPatchPaceAfterRamWrite(uint32_t address, uint32_t size) override;

    uint32_t DispatchTicks(uint32_t clientType, uint32_t batchedTicks);

   protected:
    void OnSetFramebufferDirty() override;
    bool OnSleep() override;
    bool MayWakeFromInterrupt() override;
    void OnInterruptWhileSleeping(uint8_t source) override;
    void OnEnteredSleep() override;
    void OnWakeup() override;
    void OnSetAudioQueue(struct AudioQueue *audioQueue) override;
    void OnSetPcmOutputEnabled() override;
    void OnSetPcmSuspended() override;
    void OnSetPcmInputEnabled() override;
    void OnSetMicQueue(struct AudioQueue *micQueue) override;
    void OnSdInsert() override;
    void OnSdRemount() override;
    void OnSdEject() override;
    void OnPenUp() override;
    void OnWatchdogReset() override;
    void OnPendingReset() override;
    uint64_t NextInputEvent() override;
    bool CpuHeldInReset() override;
    bool CanWake() override;
    void OnPrepareSave(Savestate<ChunkType> &state) override;

    void OnTouch(int x, int y);
    void OnEngageKey(KeyId key, bool down);
    void OnReset();

    void OnLoad(SavestateLoader<ChunkType> &loader);

    template <typename T>
    void OnSave(T &savestate);

   private:
    void AllocateBuffers();
    void SetupScheduler();
    void SchedulePcmTask();

    void CycleBatch0();
    bool Batch0Required();

    void UpdateSchedulePcm();

    static void RescheduleCB(void *ctx, uint32_t task);
    static uint64_t GetTimeCB(void *ctx);

   private:
    uint8_t socRev{0};

    PxaUart *ffUart{nullptr}, *hwUart{nullptr}, *stUart{nullptr}, *btUart{nullptr};
    PxaSsp *ssp[3]{nullptr, nullptr, nullptr};
    PxaGpio *gpio{nullptr};
    PxaAC97 *ac97{nullptr};
    PxaDma *dma{nullptr};
    PxaI2s *i2s{nullptr};
    PxaI2c *i2c{nullptr};
    PxaIc *ic{nullptr};

    PxaMemCtrlr *memCtrl{nullptr};
    PxaPwrClk *pwrClk{nullptr};
    PxaI2c *pwrI2c{nullptr};
    PxaPwm *pwm[4]{nullptr, nullptr, nullptr, nullptr};
    PxaTimr *tmr{nullptr};
    PxaMmc *mmc{nullptr};
    PxaRtc *rtc{nullptr};
    PxaLcd *lcd{nullptr};
    ArmRam *sram{nullptr};
    ArmRam *ramMirror{nullptr};  // mirror for ram termination
    Device *dev{nullptr};
    Keypad *kp{nullptr};

    VSD *vSD{nullptr};

    uint64_t pacePatchScanCycles{0};
    uint32_t pacePatchCandidate{0};
    bool sdPacePatchBlocked{false};
    bool sdMmcActivitySeen{false};
    uint64_t sdMmcLastActivity{0};
    uint8_t orientationSyncCountdown{0};
    uint8_t orientationSyncRetries{0};
    size_t cifSavestateFrameBytes{0};

    MemoryBuffer bufferNand{};
    MemoryBuffer bufferLcd{};
    MemoryBuffer bufferSram{};

    union {
        // 25x/26x
        struct {
            Pxa255dsp *dsp;
            Pxa255Udc *udc1;
        };
        // PXA27x
        struct {
            Pxa270wmmx *wmmx;
            Pxa270Udc *udc2;
            PxaCif *cif;
            PxaImc *imc;
            PxaKpc *kpc;
        };
        void *__zeroInit[5]{nullptr};
    };
};

#endif  // _SOC_PXA_H_
