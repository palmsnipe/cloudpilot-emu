#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>

#include "CPU.h"
#include "MMU.h"
#include "mem.h"
#include "patch_dispatch.h"
#include "pace_patch.h"
#include "system_state.h"
#include "pxa_PwrClk.h"
#include "pxa_PWM.h"
#include "pxa_RTC.h"
#include "pxa_DMA.h"
#include "pxa_UART.h"
#include "pxa_SSP.h"
#include "pxa_I2S.h"
#include "pxa_identity.h"
#include "savestate/savestateAll.h"
#include "../../src/uarm/uarm/pxa270_WMMX.cpp"

static bool ramAccess(void* data, uint32_t addr, uint_fast8_t size, bool write, void* buf) {
    if (addr + size > 65536) return false;
    if (write) std::memcpy(static_cast<uint8_t*>(data) + addr, buf, size);
    else std::memcpy(buf, static_cast<uint8_t*>(data) + addr, size);
    return true;
}
struct CpuStateHarness {
    ArmCpu* cpu;
    template <class T> void Save(T& state) { cpuSave(cpu, state); }
    void Load(SavestateLoader<ChunkType>& loader) { cpuLoad(cpu, loader); }
};

struct DeviceStateHarness {
    PxaPwm* pwm0; PxaPwm* pwm1; PxaPwrClk* power;
    template <class T> void Save(T& state) {
        pxaPwmSave(pwm0, state, 0); pxaPwmSave(pwm1, state, 1); pxaPwrClkSave(power, state);
    }
    void Load(SavestateLoader<ChunkType>& loader) {
        pxaPwmLoad(pwm0, loader, 0); pxaPwmLoad(pwm1, loader, 1); pxaPwrClkLoad(power, loader);
    }
};
static void reschedule(void*, uint32_t) {}
int main(int argc, char** argv) {
    alignas(8) uint8_t memData[65536] = {};
    const uint32_t code[] = {
        0xe3e00000, // mvn r0, #0
        0xe3a01001, // mov r1, #1
        0xe0902001, // adds r2, r0, r1
        0x13a030ff, // movne r3, #255
        0x03a03009, // moveq r3, #9
        0xe16f4f11, // clz r4, r1
        0xee010002, // CDP p0: WOR wr0, wr1, wr2
        0xe3a07029, // mov r7, #0x29
        0xe12fff17, // bx r7
        0xe1a00000, // nop
        0x35032509  // thumb movs r5,#9; adds r5,#3
    };
    std::memcpy(memData, code, sizeof(code));
    const uint32_t alu[] = {0xe0902001, 0xe0b02001, 0xe0502001, 0xe0d02001};
    const uint32_t simd[] = {0xee010182, 0xee110182};
    std::memcpy(memData + 0x80, alu, sizeof(alu));
    std::memcpy(memData + 0xa0, simd, sizeof(simd));
    uint32_t mrcid = 0xee102f10; std::memcpy(memData + 0xb0, &mrcid, sizeof(mrcid));
    const uint32_t alignCode[] = {0xee010f10, 0xee112f10}; // write, read CP15 control
    std::memcpy(memData + 0xb4, alignCode, sizeof(alignCode));
    auto* mem = memInit();
    if (!memRegionAdd(mem, 0, sizeof(memData), ramAccess, memData)) std::abort();
    auto* patch = initPatchDispatch();
    auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1, pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2),
                        patch, createPacePatch(), createSystemState());
    patchDispatchSetCpu(patch, cpu);
    auto* wmmx = pxa270wmmxInit(cpu);
    cpuSetCPAR(cpu, 0xffff);
    wmmx->wR[1].v64 = 0x8000000000000010ULL;
    wmmx->wR[2].v64 = 0x0000000000000021ULL;
    auto* power = pxaPwrClkInit(cpu, mem, nullptr, true);
    auto* pwm0 = pxaPwmInit(mem, PXA_PWM0_BASE);
    auto* pwm1 = pxaPwmInit(mem, PXA_PWM1_BASE);
    auto* ic = pxaIcInit(cpu, mem, nullptr, 2);
    auto* dma = pxaDmaInit(mem, {reschedule, nullptr}, ic);
    pxaRtcInit(mem, ic);
    pxaUartInit(mem, {reschedule, nullptr}, ic, dma, PXA_FFUART_BASE, PXA_I_FFUART,
                DMA_CMR_FFUART_RX);
    auto write = [mem](uint32_t addr, uint32_t val) { if (!memAccess(mem, addr, 4, true, &val)) std::abort(); };
    auto read = [mem](uint32_t addr) { uint32_t val = 0; if (!memAccess(mem, addr, 4, false, &val)) std::abort(); return val; };
    if (argc > 1 && std::strcmp(argv[1], "uart") == 0) {
        std::puts("Enabling FFUART DMA; should return"); std::fflush(stdout);
        write(PXA_FFUART_BASE + 4, 0x80); return 0;
    }
    write(PXA_PWM0_BASE, 0x11); write(PXA_PWM1_BASE, 0x22); write(0x40f00038, 0x100);
    auto* ssp = pxaSspInit(mem, {reschedule, nullptr}, ic, dma, PXA_SSP1_BASE, PXA_I_SSP, DMA_CMR_SSP_RX);
    write(0x40000134, 0x81); write(0x40000138, 0x82); // map SSP1 RX to ch1 and TX to ch2
    write(PXA_SSP1_BASE, (1 << 20) | 0x80 | 15); // enable, 32-bit data
    write(PXA_SSP1_BASE + 4, (1 << 21) | (1 << 6) | 4); // TX DMA enable, TFT=1, loopback
    write(PXA_SSP1_BASE + 0x10, 0xdeadbeef);
    std::printf("SSP1 TX request enabled: DCSR1=%#x DCSR2=%#x (expected request on ch2, not ch1)\n", read(0x40000004), read(0x40000008));
    pxaSspPeriodic(ssp);
    std::printf("SSP1 32-bit loopback=%#x (expected 0xdeadbeef)\n", read(PXA_SSP1_BASE + 0x10));
    write(PXA_SSP1_BASE + 8, 0x80);
    std::printf("SSP1 SSSR after clearing ROR=%#x (expected ROR bit 0)\n", read(PXA_SSP1_BASE + 8));
    pxaI2sInit(mem, ic, dma);
    write(0x40400000, 0x0101); // TFTH=1 (trigger below 2 entries), ENB=1
    write(0x40400080, 0x12345678); // one FIFO entry
    std::printf("I2S TFTH=1, one FIFO entry: SASR0=%#x (expected TFS bit 0x8)\n", read(0x4040000c));
    DeviceStateHarness dh{pwm0, pwm1, power}; Savestate<ChunkType> ds;
    if (!ds.Save(dh)) std::abort();
    write(PXA_PWM0_BASE, 0); write(PXA_PWM1_BASE, 0); write(0x40f00038, 0);
    SavestateLoader<ChunkType> dl; if (!dl.Load(ds.GetBuffer(), ds.GetSize(), dh)) std::abort();
    std::printf("PWM1 after save/load=%#x (expected 0x22); PSTR=%#x (expected 0x100)\n", read(PXA_PWM1_BASE), read(0x40f00038));
    write(0x40900000, 0x12345678);
    std::printf("RTC RCNR after write=%#x (expected 0x12345678)\n", read(0x40900000));
    uint32_t original = 0x78563412; std::memcpy(memData + 0x1000, &original, 4);
    write(0x40000000, 0x40000000); // DCSR0 NODESCFETCH
    write(0x40000204, 0x1000); write(0x40000208, 0x2000); // DSADR0, DTADR0
    write(0x4000020c, 0xc0010004); // increment both, burst=8, width=0, length=4
    write(0x40000000, 0xc0000000);
    if (argc > 1 && std::strcmp(argv[1], "dma") == 0) {
        std::puts("Running valid memory-to-memory DMA; should complete"); std::fflush(stdout);
        pxaDmaPeriodic(dma);
        std::printf("DMA result: dest=%#x DCSR=%#x (expected 0x78563412 without bus error)\n", read(0x2000), read(0x40000000)); return 0;
    }
    uint32_t dpcsr=0;
    std::printf("DPCSR read accepted=%d (expected 1)\n", memAccess(mem, 0x400000a4, 4, false, &dpcsr));
    uint32_t v = 1;
    if (!memAccess(mem, 0x40f00050, 4, true, &v)) std::abort();
    if (!memAccess(mem, 0x40f00054, 4, true, &v)) std::abort();
    v = 0;
    if (!memAccess(mem, 0x40f00050, 4, false, &v)) std::abort();
    std::printf("PKWR after writing PKSR: %#x (expected 0x1)\n", v);
    for (int i = 0; i < 7; ++i) cpuCyclePure(cpu);
    std::printf("ARM ADDS: r2=%#x, CPSR NZCV=%#x (expected 0, 0x60000000)\n", cpuGetRegExternal(cpu, 2), cpuGetRegExternal(cpu, 16) & 0xf0000000);
    std::printf("ARM conditions/CLZ: r3=%u r4=%u (expected 9, 31)\n", cpuGetRegExternal(cpu, 3), cpuGetRegExternal(cpu, 4));
    std::printf("Wireless MMX WOR: wr0=%#llx wCASF=%#x (expected 0x8000000000000031, 0x80000000)\n", (unsigned long long)wmmx->wR[0].v64, wmmx->wCASF);
    CpuStateHarness h{cpu};
    Savestate<ChunkType> state;
    if (!state.Save(h)) std::abort();
    wmmx->wR[0].v64 = 0x1234;
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(state.GetBuffer(), state.GetSize(), h)) std::abort();
    std::printf("WMMX wr0 after CPU save/load: %#llx (expected 0x8000000000000031)\n", (unsigned long long)wmmx->wR[0].v64);
    for (int i = 0; i < 4; ++i) cpuCyclePure(cpu);
    std::printf("ARM-to-Thumb BX and arithmetic: thumb=%d r5=%u (expected 1, 12)\n", cpuIsThumb(cpu), cpuGetRegExternal(cpu, 5));
    cpuSetReg(cpu,16,ARM_SR_MODE_SVC|ARM_SR_I|ARM_SR_F); cpuSetReg(cpu,15,0xb0); cpuCyclePure(cpu);
    std::printf("PXA270 C0 CP15 CPU ID: %#x (expected 0x69054114; 0x49265013 is JTAG ID)\n", cpuGetRegExternal(cpu,2));
    cpuSetReg(cpu,16,ARM_SR_MODE_SVC|ARM_SR_I|ARM_SR_F); cpuSetReg(cpu,0,0x70); cpuSetReg(cpu,15,0xb4);
    cpuCyclePure(cpu); cpuCyclePure(cpu);
    uint32_t unaligned = 0;
    const bool unalignedOk = cpuMemOpExternal(cpu, &unaligned, 0x1001, 4, false);
    std::printf("CP15 control after clearing A=%#x; unaligned read accepted=%d (expected A=0 and accepted)\n", cpuGetRegExternal(cpu,2), unalignedOk);
    uint32_t seed = 0x26927001;
    auto random32 = [&seed]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };
    unsigned failures = 0;
    unsigned perOp[4] = {};
    for (int op = 0; op < 4; ++op) for (int i = 0; i < 5000; ++i) {
        uint32_t a = random32(), b = random32(), carry = random32() & 1;
        uint32_t carryIn = op == 1 ? carry : 0;
        uint32_t borrow = op == 3 ? !carry : 0;
        uint64_t wide = op < 2 ? uint64_t(a) + b + carryIn : uint64_t(a) - b - borrow;
        uint32_t result = uint32_t(wide);
        bool outCarry = op < 2 ? (wide >> 32) : uint64_t(a) >= uint64_t(b) + borrow;
        bool overflow = op < 2 ? (~(a ^ b) & (a ^ result) & 0x80000000u) : ((a ^ b) & (a ^ result) & 0x80000000u);
        uint32_t expected = (result & 0x80000000u) | (result == 0 ? ARM_SR_Z : 0) | (outCarry ? ARM_SR_C : 0) | (overflow ? ARM_SR_V : 0);
        cpuSetReg(cpu, 16, ARM_SR_MODE_SVC | ARM_SR_I | ARM_SR_F | (carry ? ARM_SR_C : 0));
        cpuSetReg(cpu, 0, a); cpuSetReg(cpu, 1, b); cpuSetReg(cpu, 15, 0x80 + op * 4);
        cpuCyclePure(cpu);
        uint32_t got = cpuGetRegExternal(cpu, 2), flags = cpuGetRegExternal(cpu, 16) & 0xf0000000u;
        if (got != result || flags != expected) {
            ++perOp[op];
            if (++failures <= 3) std::printf("ALU mismatch op=%d a=%#x b=%#x c=%u got=%#x/%#x expected=%#x/%#x\n", op,a,b,carry,got,flags,result,expected);
        }
    }
    std::printf("ARM ADD/ADC/SUB/SBC random cases: 20000, mismatches=%u (%u/%u/%u/%u)\n", failures, perOp[0], perOp[1], perOp[2], perOp[3]);
    cpuSetReg(cpu,16,ARM_SR_MODE_SVC|ARM_SR_I|ARM_SR_F); cpuSetReg(cpu,0,0x80000000); cpuSetReg(cpu,1,0); cpuSetReg(cpu,15,0x84); cpuCyclePure(cpu);
    std::printf("ADCS 0x80000000 + 0 + carry 0: result=%#x NZCV=%#x (expected 0x80000000 / 0x80000000)\n", cpuGetRegExternal(cpu,2), cpuGetRegExternal(cpu,16)&0xf0000000u);
    failures = 0;
    for (int op = 0; op < 2; ++op) for (int i = 0; i < 5000; ++i) {
        uint64_t a = (uint64_t(random32()) << 32) | random32();
        uint64_t b = (uint64_t(random32()) << 32) | random32();
        uint64_t expected = 0;
        for (int lane = 0; lane < 8; ++lane) {
            unsigned sum = ((a >> (lane*8)) & 255) + ((b >> (lane*8)) & 255);
            expected |= uint64_t(op && sum > 255 ? 255 : sum & 255) << (lane*8);
        }
        wmmx->wR[1].v64 = a; wmmx->wR[2].v64 = b;
        cpuSetReg(cpu, 16, ARM_SR_MODE_SVC | ARM_SR_I | ARM_SR_F);
        cpuSetReg(cpu, 15, 0xa0 + op * 4); cpuCyclePure(cpu);
        if (wmmx->wR[0].v64 != expected) ++failures;
    }
    std::printf("WMMX byte ADD/unsigned saturating ADD random cases: 10000, data mismatches=%u\n", failures);
    auto* mmu = cpuGetMMU(cpu);
    if (argc > 1 && std::strcmp(argv[1], "fault") == 0) {
        mmuSetTTP(mmu, 0x4000); mmuSetDomainCfg(mmu, 0);
        uint32_t faultValue = 0; cpuMemOpExternal(cpu, &faultValue, 0x10000010, 4, true);
        std::puts("MMU fault returned without crash"); return 0;
    }
    uint32_t descriptor = 0x20000000 | (3u << 5) | (3u << 10) | 2;
    std::memcpy(memData + 0x4400, &descriptor, sizeof(descriptor));
    mmuSetTTP(mmu,0x4000); mmuSetDomainCfg(mmu,0);
    auto r = mmuTranslate(mmu,0x10000010,true,false);
    auto w = mmuTranslate(mmu,0x10000010,true,true);
    std::printf("MMU domain 3 no access: read_ok=%d write_ok=%d write_fsr=%#x (expected both fault, section FSR 0x39)\n", MMU_TRANSLATE_RESULT_OK(r), MMU_TRANSLATE_RESULT_OK(w), MMU_TRANSLATE_RESULT_FSR(w));
    descriptor = 0x20000000 | (3u << 5) | 2;
    std::memcpy(memData + 0x4400, &descriptor, sizeof(descriptor));
    mmuTlbFlush(mmu); mmuSetDomainCfg(mmu,1u << 6); mmuSetS(mmu,false); mmuSetR(mmu,false);
    r = mmuTranslate(mmu,0x10000010,false,false); w = mmuTranslate(mmu,0x10000010,false,true);
    std::printf("MMU domain 3 client AP=0 S=R=0 user: read_ok=%d write_ok=%d (expected both fault)\n", MMU_TRANSLATE_RESULT_OK(r), MMU_TRANSLATE_RESULT_OK(w));
}
