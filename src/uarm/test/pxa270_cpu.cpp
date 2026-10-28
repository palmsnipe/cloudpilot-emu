#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <cstring>
#include <vector>

#include "CPU.h"
#include "MMU.h"
#include "mem.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "pxa270_WMMX.h"
#include "pxa_identity.h"
#include "pxa_PwrClk.h"
#include "pxa_IC.h"
#include "system_state.h"
#include "savestate/savestateAll.h"

namespace {
    struct Memory {
        std::vector<uint8_t> bytes = std::vector<uint8_t>(0x110000);

        static bool Access(void* data, uint32_t address, uint_fast8_t size, bool write,
                           void* buffer) {
            auto& bytes = static_cast<Memory*>(data)->bytes;
            if (static_cast<uint64_t>(address) + size > bytes.size()) return false;
            if (write)
                std::memcpy(bytes.data() + address, buffer, size);
            else
                std::memcpy(buffer, bytes.data() + address, size);
            return true;
        }

        void Put32(uint32_t address, uint32_t value) {
            std::memcpy(bytes.data() + address, &value, sizeof(value));
        }
    };

    struct CpuStateHarness {
        ArmCpu* cpu;
        bool injected = false;

        template <typename T>
        void Save(T& state) {
            if (injected) cpuPrepareInjectedCall(cpu, state);
            else cpuSave(cpu, state);
        }
        void Load(SavestateLoader<ChunkType>& loader) {
            if (injected) cpuFinishInjectedCall(cpu, loader);
            else cpuLoad(cpu, loader);
        }
    };
    struct PmuStateHarness {
        PxaPwrClk* power;
        template <typename T> void Save(T& state) { pxaPwrClkSave(power, state); }
        void Load(SavestateLoader<ChunkType>& loader) { pxaPwrClkLoad(power, loader); }
    };

    TEST(Pxa270CpuTest, CoprocessorMemoryFaultsBecomeGuestDataAborts) {
        Memory memory;
        auto* mem = memInit();
        ASSERT_TRUE(memRegionAdd(mem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* patch = initPatchDispatch();
        auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1, pxaCpuIdForSocRev(2),
                            pxaCacheIdForSocRev(2), patch, createPacePatch(), createSystemState());
        patchDispatchSetCpu(patch, cpu);
        pxa270wmmxInit(cpu);
        cpuSetCPAR(cpu, 3);

        memory.Put32(0x4000, 0x00000c02);  // domain 0, AP=3, map code and vectors
        memory.Put32(0x10, 0xee152f10);     // MRC p15, 0, r2, c5, c0, 0 (FSR)
        memory.Put32(0x14, 0xee163f10);     // MRC p15, 0, r3, c6, c0, 0 (FAR)
        memory.Put32(0x100, 0xed900100);    // WLDRW wr0, [r0]
        memory.Put32(0x104, 0xed800100);    // WSTRW wr0, [r0]
        memory.Put32(0x108, 0xed900200);    // LDC p2, c0, [r0] (CP2 disabled)
        auto* mmu = cpuGetMMU(cpu);
        mmuSetTTP(mmu, 0x4000);
        mmuSetDomainCfg(mmu, 1 | (1 << 6));

        uint32_t value = 0;
        EXPECT_FALSE(cpuMemOpExternal(cpu, &value, 0x10000010, 4, true));

        auto checkFault = [&](uint32_t instruction, uint32_t mode, uint8_t expectedStatus) {
            cpuSetReg(cpu, ARM_REG_NUM_CPSR, mode | ARM_SR_I | ARM_SR_F);
            cpuSetReg(cpu, 0, 0x10000010);
            cpuSetReg(cpu, 15, instruction);
            cpuCyclePure(cpu);
            EXPECT_EQ(cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & ARM_SR_M, ARM_SR_MODE_ABT);
            EXPECT_EQ(cpuGetRegisters(cpu)[15], ARM_VECTOR_OFFT_D_ABT);
            EXPECT_EQ(cpuGetRegExternal(cpu, 14), instruction + 8);
            cpuCyclePure(cpu);
            cpuCyclePure(cpu);
            EXPECT_EQ(cpuGetRegExternal(cpu, 2), expectedStatus);
            EXPECT_EQ(cpuGetRegExternal(cpu, 3), 0x10000010u);
        };

        checkFault(0x100, ARM_SR_MODE_SVC, 0x05);  // missing section
        memory.Put32(0x4400, (3u << 5) | (1u << 10) | 2u);  // domain 3, AP=1
        mmuTlbFlush(mmu);
        checkFault(0x100, ARM_SR_MODE_USR, 0x3d);  // user read denied
        memory.Put32(0x4400, (3u << 5) | (2u << 10) | 2u);  // user read-only
        mmuTlbFlush(mmu);
        checkFault(0x104, ARM_SR_MODE_USR, 0x3d);  // user write denied

        cpuSetReg(cpu, ARM_REG_NUM_CPSR, ARM_SR_MODE_SVC | ARM_SR_I | ARM_SR_F);
        cpuSetReg(cpu, 0, 0x10000010);
        cpuSetReg(cpu, 15, 0x108);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & ARM_SR_M, ARM_SR_MODE_UND);
        EXPECT_EQ(cpuGetRegisters(cpu)[15], ARM_VECTOR_OFFT_UND);
    }

    TEST(Pxa270CpuTest, AdcsFlagsRotationAndCp15Identity) {
        Memory memory;
        auto* mem = memInit();
        ASSERT_TRUE(memRegionAdd(mem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* patch = initPatchDispatch();
        auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                            pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), patch,
                            createPacePatch(), createSystemState());
        patchDispatchSetCpu(patch, cpu);
        memory.Put32(0x100, 0xe0b02001);  // ADCS r2, r0, r1
        memory.Put32(0x104, 0xe3a04001);  // MOV r4, #1 (zero immediate rotation)
        memory.Put32(0x108, 0xe3a04102);  // MOV r4, #0x80000000
        memory.Put32(0x10c, 0xee102f10);  // processor ID
        memory.Put32(0x110, 0xee103f30);  // cache type

        uint32_t seed = 0x26927001;
        auto random = [&seed]() {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            return seed;
        };
        for (unsigned i = 0; i < 5000; ++i) {
            const uint32_t a = random(), b = random(), carry = random() & 1;
            const uint64_t wide = uint64_t(a) + b + carry;
            const uint32_t result = static_cast<uint32_t>(wide);
            const int64_t signedSum = int64_t(int32_t(a)) + int64_t(int32_t(b)) + carry;
            const bool overflow = signedSum > std::numeric_limits<int32_t>::max() ||
                                  signedSum < std::numeric_limits<int32_t>::min();
            const uint32_t expected = (result & ARM_SR_N) | (result == 0 ? ARM_SR_Z : 0) |
                                      ((wide >> 32) ? ARM_SR_C : 0) | (overflow ? ARM_SR_V : 0);
            cpuSetReg(cpu, ARM_REG_NUM_CPSR, ARM_SR_MODE_SVC | (carry ? ARM_SR_C : 0));
            cpuSetReg(cpu, 0, a);
            cpuSetReg(cpu, 1, b);
            cpuSetReg(cpu, 15, 0x100);
            cpuCyclePure(cpu);
            ASSERT_EQ(cpuGetRegExternal(cpu, 2), result) << "case " << i;
            ASSERT_EQ(cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & 0xf0000000u, expected)
                << "case " << i << " a=" << a << " b=" << b << " carry=" << carry;
        }
        cpuSetReg(cpu, 15, 0x104);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 4), 1u);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 4), 0x80000000u);
        cpuCyclePure(cpu);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 0x69054114u);
        EXPECT_EQ(cpuGetRegExternal(cpu, 3), 0x0b1aa1aau);
        EXPECT_EQ(pxaCpuIdForSocRev(0), 0x69052d06u);
        EXPECT_EQ(pxaCacheIdForSocRev(0), 0x0b16a16au);
        EXPECT_EQ(pxaCpuIdForSocRev(1), 0x69052d06u);
        EXPECT_EQ(pxaCacheIdForSocRev(1), 0x0b16a16au);
    }
    TEST(Pxa270CpuTest, AlignmentControlAndLegacyUnalignedWordAccess) {
        Memory memory;
        auto* mem = memInit();
        ASSERT_TRUE(memRegionAdd(mem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* patch = initPatchDispatch();
        auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                            pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), patch,
                            createPacePatch(), createSystemState());
        patchDispatchSetCpu(patch, cpu);
        memory.Put32(0x100, 0xee010f10);  // MCR control
        memory.Put32(0x104, 0xee116f10);  // MRC control to r6
        memory.Put32(0x108, 0xe5912000);  // LDR r2, [r1]
        memory.Put32(0x10c, 0xe5813000);  // STR r3, [r1]
        memory.Put32(0x110, 0xe891000c);  // LDM r1, {r2, r3}
        memory.Put32(0x800, 0x44332211);
        memory.Put32(0x804, 0x88776655);

        cpuSetReg(cpu, 0, 0x70);  // clear A
        cpuSetReg(cpu, 1, 0x801);
        cpuSetReg(cpu, 15, 0x100);
        cpuCyclePure(cpu);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 6) & 2u, 0u);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 0x11443322u);
        cpuSetReg(cpu, 3, 0xaabbccdd);
        cpuCyclePure(cpu);
        uint32_t stored = 0;
        std::memcpy(&stored, memory.bytes.data() + 0x800, 4);
        EXPECT_EQ(stored, 0xaabbccddu);
        cpuCyclePure(cpu);  // LDM aligns each transfer without LDR rotation
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 0xaabbccddu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 3), 0x88776655u);

        cpuSetReg(cpu, 0, 0x72);  // set A
        cpuSetReg(cpu, 15, 0x100);
        cpuCyclePure(cpu);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 6) & 2u, 2u);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & ARM_SR_M, ARM_SR_MODE_ABT);
        EXPECT_EQ(cpuGetRegisters(cpu)[15], ARM_VECTOR_OFFT_D_ABT);
    }
    TEST(Pxa270CpuTest, MmuTransitionFinishesAlreadyFetchedInstructionsAndRestoresSnapshot) {
        Memory memory;
        auto* mem = memInit();
        ASSERT_TRUE(memRegionAdd(mem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* patch = initPatchDispatch();
        auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                            pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), patch,
                            createPacePatch(), createSystemState());
        patchDispatchSetCpu(patch, cpu);
        memory.Put32(0x4000, 0x00100c02);  // VA 0 maps to PA 0x100000
        memory.Put32(0x80, 0xee021f10);    // MCR p15, 0, r1, c2, c0, 0
        memory.Put32(0x100, 0xee010f10);   // enable MMU
        memory.Put32(0x104, 0xe3a02001);   // old mapping: MOV r2, #1
        memory.Put32(0x108, 0xe3a03002);   // old mapping: MOV r3, #2
        memory.Put32(0x10c, 0xe1a0f004);   // branch out of the fetched line
        memory.Put32(0x100104, 0xe3a02009); // new mapping would set r2 to 9
        memory.Put32(0x100108, 0xe3a03009);
        memory.Put32(0x10010c, 0xeafffffe);
        memory.Put32(0x100200, 0xe3a06007); // branch target uses new mapping
        cpuSetReg(cpu, 1, 0x4000);
        cpuSetReg(cpu, 15, 0x80);
        cpuCycle<ARM_MEMORY_SYSTEM_MMU, false>(cpu, 1);
        mmuSetDomainCfg(cpuGetMMU(cpu), 3);
        cpuSetReg(cpu, 0, 0x71);
        cpuSetReg(cpu, 4, 0x200);
        cpuSetReg(cpu, 15, 0x100);
        cpuCycle<ARM_MEMORY_SYSTEM_MMU, false>(cpu, 1);

        CpuStateHarness target{cpu};
        Savestate<ChunkType> snapshot;
        ASSERT_TRUE(snapshot.Save(target));
        for (unsigned i = 0; i < 4; ++i) cpuCycle<ARM_MEMORY_SYSTEM_MMU, false>(cpu, 1);
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 1u);
        EXPECT_EQ(cpuGetRegExternal(cpu, 3), 2u);
        EXPECT_EQ(cpuGetRegExternal(cpu, 6), 7u);

        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(snapshot.GetBuffer(), snapshot.GetSize(), target));
        for (unsigned i = 0; i < 4; ++i) cpuCycle<ARM_MEMORY_SYSTEM_MMU, false>(cpu, 1);
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 1u);
        EXPECT_EQ(cpuGetRegExternal(cpu, 3), 2u);
        EXPECT_EQ(cpuGetRegExternal(cpu, 6), 7u);
    }
    TEST(Pxa270CpuTest, ProcessIdChangesCodeDataAndFaultAddresses) {
        Memory memory;
        auto* mem = memInit();
        ASSERT_TRUE(memRegionAdd(mem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* patch = initPatchDispatch();
        auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                            pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), patch,
                            createPacePatch(), createSystemState());
        patchDispatchSetCpu(patch, cpu);
        memory.Put32(0x4000, 0x00000c0a);      // VA 0 -> PA 0, cacheable
        memory.Put32(0x4080, 0x00100c0a);      // MVA 0x02000000 -> PA 0x100000
        memory.Put32(0x100, 0xe3a02001);       // MOV r2, #1
        memory.Put32(0x100100, 0xe3a02002);    // MOV r2, #2
        memory.Put32(0x100104, 0xe5912000);    // LDR r2, [r1]
        memory.Put32(0x100010, 0xee152f10);    // MRC FSR
        memory.Put32(0x100014, 0xee163f10);    // MRC FAR
        memory.Put32(0x200, 0x11111111);
        memory.Put32(0x100200, 0x22222222);
        mmuSetTTP(cpuGetMMU(cpu), 0x4000);
        mmuSetDomainCfg(cpuGetMMU(cpu), 3);

        cpuSetReg(cpu, 15, 0x100);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 1u);
        uint32_t data = 0;
        ASSERT_TRUE(cpuMemOpExternal(cpu, &data, 0x200, 4, false));
        EXPECT_EQ(data, 0x11111111u);

        cpuSetPid(cpu, 0x02000000);
        cpuSetReg(cpu, 15, 0x100);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 2u);  // old cache line must not be reused
        ASSERT_TRUE(cpuMemOpExternal(cpu, &data, 0x200, 4, false));
        EXPECT_EQ(data, 0x22222222u);
        ASSERT_TRUE(cpuMemOpExternal(cpu, &data, 0x02000200, 4, false));
        EXPECT_EQ(data, 0x22222222u);  // already-high addresses are not remapped

        cpuSetReg(cpu, 1, 0x00100010);
        cpuSetReg(cpu, 15, 0x104);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & ARM_SR_M, ARM_SR_MODE_ABT);
        cpuCyclePure(cpu);
        cpuCyclePure(cpu);
        EXPECT_EQ(cpuGetRegExternal(cpu, 2), 0x05u);
        EXPECT_EQ(cpuGetRegExternal(cpu, 3), 0x02100010u);
        cpuReset(cpu, 0);
        EXPECT_EQ(cpuGetPid(cpu), 0u);
    }
    TEST(Pxa270CpuTest, WirelessMmxSurvivesSnapshotsAndInjectedCalls) {
        Memory memory;
        auto* mem = memInit();
        ASSERT_TRUE(memRegionAdd(mem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* patch = initPatchDispatch();
        auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                            pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), patch,
                            createPacePatch(), createSystemState());
        patchDispatchSetCpu(patch, cpu);
        pxa270wmmxInit(cpu);
        cpuSetCPAR(cpu, 3);
        memory.Put32(0x100, 0xec410000);  // TMCRR wr0, r0, r1
        memory.Put32(0x104, 0xec532000);  // TMRRC r2, r3, wr0
        memory.Put32(0x108, 0xee030110);  // TMCR wCASF, r0
        memory.Put32(0x10c, 0xee134110);  // TMRC r4, wCASF
        memory.Put32(0x110, 0xee021110);  // TMCR wCSSF, r1
        memory.Put32(0x114, 0xee125110);  // TMRC r5, wCSSF
        memory.Put32(0x118, 0xee080110);  // TMCR wCGR0, r0
        memory.Put32(0x11c, 0xee186110);  // TMRC r6, wCGR0

        auto run = [cpu](uint32_t address) {
            cpuSetReg(cpu, 15, address);
            cpuCyclePure(cpu);
        };
        auto setValues = [&](uint32_t lo, uint32_t hi) {
            cpuSetReg(cpu, 0, lo);
            cpuSetReg(cpu, 1, hi);
            run(0x100); run(0x108); run(0x110); run(0x118);
        };
        auto expectValues = [&](uint32_t lo, uint32_t hi) {
            run(0x104); run(0x10c); run(0x114); run(0x11c);
            EXPECT_EQ(cpuGetRegExternal(cpu, 2), lo);
            EXPECT_EQ(cpuGetRegExternal(cpu, 3), hi);
            EXPECT_EQ(cpuGetRegExternal(cpu, 4), lo);
            EXPECT_EQ(cpuGetRegExternal(cpu, 5), hi & 0xff);
            EXPECT_EQ(cpuGetRegExternal(cpu, 6), lo);
        };

        for (bool injected : {false, true}) {
            SCOPED_TRACE(injected);
            setValues(0x12345678, 0x89abcdef);
            CpuStateHarness harness{cpu, injected};
            Savestate<ChunkType> state;
            ASSERT_TRUE(state.Save(harness));
            setValues(0x55555555, 0xaaaaaaaa);
            SavestateLoader<ChunkType> loader;
            ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), harness));
            expectValues(0x12345678, 0x89abcdef);
        }

        cpuSetPid(cpu, 0x02000000);
        setValues(0x10203040, 0x50607080);
        CpuStateHarness source{cpu};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(source));
        auto* otherMem = memInit();
        ASSERT_TRUE(memRegionAdd(otherMem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* otherPatch = initPatchDispatch();
        auto* freshCpu = cpuInit(0, otherMem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                                 pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), otherPatch,
                                 createPacePatch(), createSystemState());
        patchDispatchSetCpu(otherPatch, freshCpu);
        pxa270wmmxInit(freshCpu);
        CpuStateHarness fresh{freshCpu};
        SavestateLoader<ChunkType> freshLoader;
        ASSERT_TRUE(freshLoader.Load(state.GetBuffer(), state.GetSize(), fresh));
        EXPECT_EQ(cpuGetPid(freshCpu), 0x02000000u);
        for (uint32_t address : {0x104u, 0x10cu, 0x114u, 0x11cu}) {
            cpuSetReg(freshCpu, 15, address);
            cpuCyclePure(freshCpu);
        }
        EXPECT_EQ(cpuGetRegExternal(freshCpu, 2), 0x10203040u);
        EXPECT_EQ(cpuGetRegExternal(freshCpu, 3), 0x50607080u);
        EXPECT_EQ(cpuGetRegExternal(freshCpu, 4), 0x10203040u);
        EXPECT_EQ(cpuGetRegExternal(freshCpu, 5), 0x80u);
        EXPECT_EQ(cpuGetRegExternal(freshCpu, 6), 0x10203040u);

        // A CPU saved without an attached Wireless MMX emulates the old
        // snapshot format, which contained no coprocessor chunk.
        auto* oldPatch = initPatchDispatch();
        auto* oldCpu = cpuInit(0, otherMem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                               pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), oldPatch,
                               createPacePatch(), createSystemState());
        patchDispatchSetCpu(oldPatch, oldCpu);
        cpuSetCPAR(oldCpu, 3);
        CpuStateHarness old{oldCpu};
        Savestate<ChunkType> oldState;
        ASSERT_TRUE(oldState.Save(old));
        SavestateLoader<ChunkType> oldLoader;
        ASSERT_TRUE(oldLoader.Load(oldState.GetBuffer(), oldState.GetSize(), fresh));
        for (uint32_t address : {0x104u, 0x10cu, 0x114u, 0x11cu}) {
            cpuSetReg(freshCpu, 15, address);
            cpuCyclePure(freshCpu);
        }
        for (unsigned reg : {2u, 3u, 4u, 5u, 6u}) EXPECT_EQ(cpuGetRegExternal(freshCpu, reg), 0u);
    }

    TEST(Pxa270CpuTest, Xscale2PmuRegistersCountAndSignalOverflow) {
        Memory memory;
        auto* mem = memInit();
        ASSERT_TRUE(memRegionAdd(mem, 0, memory.bytes.size(), Memory::Access, &memory));
        auto* patch = initPatchDispatch();
        auto* cpu = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, true, false, -1,
                            pxaCpuIdForSocRev(2), pxaCacheIdForSocRev(2), patch,
                            createPacePatch(), createSystemState());
        patchDispatchSetCpu(patch, cpu);
        auto* ic = pxaIcInit(cpu, mem, nullptr, 0);
        uint32_t suppressWake = 1;
        ASSERT_TRUE(memAccess(mem, 0x40d00014, 4, true, &suppressWake));
        auto* power = pxaPwrClkInit(cpu, mem, nullptr, true, ic);

        // CP14 XSC2 encodings from Intel XScale Core Developer's Manual table 7-22.
        memory.Put32(0x100, 0xee000e11); // MCR p14, 0, r0, c0, c1, 0  PMNC
        memory.Put32(0x104, 0xee010e11); // CCNT
        memory.Put32(0x108, 0xee040e11); // INTEN
        memory.Put32(0x10c, 0xee050e11); // FLAG
        memory.Put32(0x110, 0xee080e11); // EVTSEL
        memory.Put32(0x114, 0xee000e12); // PMN0
        memory.Put32(0x118, 0xee101e11); // MRC PMNC -> r1
        memory.Put32(0x11c, 0xee111e11); // MRC CCNT
        memory.Put32(0x120, 0xee151e11); // MRC FLAG
        memory.Put32(0x124, 0xee101e12); // MRC PMN0
        memory.Put32(0x128, 0xe1a00000); // NOP
        auto write = [&](uint32_t addr, uint32_t value) {
            cpuSetReg(cpu, 0, value);
            cpuSetReg(cpu, 15, addr);
            cpuCyclePure(cpu);
        };
        auto read = [&](uint32_t addr) {
            cpuSetReg(cpu, 15, addr);
            cpuCyclePure(cpu);
            return cpuGetRegExternal(cpu, 1);
        };
        EXPECT_EQ(read(0x118), 0x14000000u);
        write(0x110, 0xffffff07); // PMN0: instructions; remaining counters inactive
        write(0x114, 0xfffffffe);
        write(0x108, 2);
        write(0x100, 1); // enable; this guest instruction is counted
        cpuSetReg(cpu, 15, 0x128);
        cpuCyclePure(cpu);
        EXPECT_EQ(read(0x120) & 2, 2u);
        uint32_t pending = 0;
        ASSERT_TRUE(memAccess(mem, 0x40d00010, 4, false, &pending));
        EXPECT_TRUE(pending & (1u << PXA_I_PMU));
        write(0x10c, 2); // write-one-to-clear
        ASSERT_TRUE(memAccess(mem, 0x40d00010, 4, false, &pending));
        EXPECT_FALSE(pending & (1u << PXA_I_PMU));
        write(0x100, 0); // freeze counters
        const uint32_t count = read(0x124);
        PmuStateHarness target{power};
        Savestate<ChunkType> state;
        ASSERT_TRUE(state.Save(target));
        write(0x114, 123);
        SavestateLoader<ChunkType> loader;
        ASSERT_TRUE(loader.Load(state.GetBuffer(), state.GetSize(), target));
        EXPECT_EQ(read(0x124), count);

        write(0x100, 0x0c); // reset CCNT while disabled, select divide-by-64
        write(0x100, 0x09); // enable; counts the enable instruction
        for (unsigned i = 0; i < 63; ++i) {
            cpuSetReg(cpu, 15, 0x128);
            cpuCyclePure(cpu);
        }
        write(0x100, 0x08); // disable before reading
        EXPECT_EQ(read(0x11c), 1u);
    }
}  // namespace
