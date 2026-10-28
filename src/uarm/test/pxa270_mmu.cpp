#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "CPU.h"
#include "MMU.h"
#include "icache.h"
#include "mem.h"

namespace {
    constexpr uint32_t kVirtual = 0x10000000;
    constexpr uint32_t kPhysical = 0x00100000;
    constexpr uint32_t kTable = 0x4000;
    constexpr uint32_t kL2Table = 0x8000;
    constexpr unsigned kDomain = 3;

    class PxaMmuTest : public ::testing::Test {
       protected:
        std::vector<uint8_t> bytes = std::vector<uint8_t>(0x110000);
        ArmMem* mem = memInit();
        ArmMmu* mmu = nullptr;

        static bool Access(void* data, uint32_t address, uint_fast8_t size, bool write,
                           void* buffer) {
            auto& bytes = *static_cast<std::vector<uint8_t>*>(data);
            if (static_cast<uint64_t>(address) + size > bytes.size()) return false;
            if (write)
                std::memcpy(bytes.data() + address, buffer, size);
            else
                std::memcpy(buffer, bytes.data() + address, size);
            return true;
        }

        void SetUp() override {
            ASSERT_TRUE(memRegionAdd(mem, 0, bytes.size(), Access, &bytes));
            mmu = mmuInit(mem, true);
            mmuSetTTP(mmu, kTable);
        }

        void TearDown() override {
            std::free(mmu);
            std::free(mem);
        }

        void Put32(uint32_t address, uint32_t value) {
            std::memcpy(bytes.data() + address, &value, sizeof(value));
        }

        void SetSection(unsigned ap) {
            Put32(kTable + ((kVirtual >> 20) * 4),
                  kPhysical | (kDomain << 5) | (ap << 10) | 0x0a);
            mmuTlbFlush(mmu);
        }

        void ExpectAccess(bool privileged, bool write, bool allowed, uint8_t fault) {
            // Exercise both a table walk and a subsequent TLB hit, including after a fault.
            mmuTlbFlush(mmu);
            for (unsigned pass = 0; pass < 2; ++pass) {
                const MMUTranslateResult result = mmuTranslate(mmu, kVirtual + 16, privileged, write);
                EXPECT_EQ(MMU_TRANSLATE_RESULT_OK(result), allowed)
                    << "privileged=" << privileged << " write=" << write << " pass=" << pass;
                if (allowed)
                    EXPECT_EQ(MMU_TRANSLATE_RESULT_PA(result), kPhysical + 16);
                else
                    EXPECT_EQ(MMU_TRANSLATE_RESULT_FSR(result), fault);
            }
        }
    };

    TEST_F(PxaMmuTest, SectionPermissionsAndDomainsApplyToReadsAndWrites) {
        struct Case {
            unsigned ap;
            bool s;
            bool r;
            // Bits: privileged read, privileged write, user read, user write.
            unsigned permissions;
        };
        const Case cases[] = {
            {0, false, false, 0x0}, {0, false, true, 0x5}, {0, true, false, 0x1},
            {1, false, false, 0x3}, {2, false, false, 0x7}, {3, false, false, 0xf},
        };
        for (const auto& c : cases) {
            SCOPED_TRACE(::testing::Message() << "AP=" << c.ap << " S=" << c.s << " R=" << c.r);
            SetSection(c.ap);
            mmuSetS(mmu, c.s);
            mmuSetR(mmu, c.r);
            mmuSetDomainCfg(mmu, 1u << (2 * kDomain));
            ExpectAccess(true, false, c.permissions & 1, 0x3d);
            ExpectAccess(true, true, c.permissions & 2, 0x3d);
            ExpectAccess(false, false, c.permissions & 4, 0x3d);
            ExpectAccess(false, true, c.permissions & 8, 0x3d);
        }

        SetSection(3);
        mmuSetDomainCfg(mmu, 0);
        ExpectAccess(true, false, false, 0x39);
        ExpectAccess(false, true, false, 0x39);
        SetSection(0);
        mmuSetDomainCfg(mmu, 3u << (2 * kDomain));
        ExpectAccess(false, false, true, 0);
        ExpectAccess(false, true, true, 0);
    }

    TEST_F(PxaMmuTest, PageDomainAndPermissionFaultCodes) {
        Put32(kTable + ((kVirtual >> 20) * 4), kL2Table | (kDomain << 5) | 1);
        Put32(kL2Table, kPhysical | 0x550 | 0x0a);  // AP=1 for all four subpages.
        mmuSetDomainCfg(mmu, 0);
        ExpectAccess(true, false, false, 0x3b);
        mmuSetDomainCfg(mmu, 1u << (2 * kDomain));
        ExpectAccess(false, false, false, 0x3f);
        ExpectAccess(true, true, true, 0);

        // The first-level domain is checked before an invalid second-level entry.
        Put32(kL2Table, 0);
        mmuTlbFlush(mmu);
        mmuSetDomainCfg(mmu, 0);
        ExpectAccess(true, false, false, 0x3b);
    }

    TEST_F(PxaMmuTest, ProcessIdRemapsOnlyTheLow32MiB) {
        Put32(kTable, 0x00000c02);  // VA 0 -> PA 0
        Put32(kTable + 0x80, kPhysical | 0x00000c02);  // MVA 0x02000000 -> PA 0x100000
        mmuSetDomainCfg(mmu, 3);
        mmuSetPid(mmu, 0x02000000);
        auto low = mmuTranslate(mmu, 0x100, true, false);
        auto high = mmuTranslate(mmu, 0x02000100, true, false);
        ASSERT_TRUE(MMU_TRANSLATE_RESULT_OK(low));
        ASSERT_TRUE(MMU_TRANSLATE_RESULT_OK(high));
        EXPECT_EQ(MMU_TRANSLATE_RESULT_PA(low), kPhysical + 0x100);
        EXPECT_EQ(MMU_TRANSLATE_RESULT_PA(high), kPhysical + 0x100);
        mmuSetPid(mmu, 0);
        auto unmodified = mmuTranslate(mmu, 0x100, true, false);
        ASSERT_TRUE(MMU_TRANSLATE_RESULT_OK(unmodified));
        EXPECT_EQ(MMU_TRANSLATE_RESULT_PA(unmodified), 0x100u);
    }

    TEST_F(PxaMmuTest, InstructionCacheDistinguishesUpperVirtualAddressBits) {
        const uint32_t otherVirtual = kVirtual + 0x40000000u;
        Put32(kTable + (kVirtual >> 20) * 4, 0x00000c0a);
        Put32(kTable + (otherVirtual >> 20) * 4, kPhysical | 0x00000c0a);
        Put32(0x100, 0xe3a00001);             // MOV r0, #1
        Put32(kPhysical + 0x100, 0xe3a00002); // MOV r0, #2
        mmuSetDomainCfg(mmu, 3);
        auto* ic = icacheInit(mem, mmu);
        for (unsigned pass = 0; pass < 4; ++pass) {
            const bool high = pass & 1;
            uint_fast8_t fault = 0;
            uint32_t instruction = 0, decoded = 0;
            ASSERT_TRUE((icacheFetch<ARM_MEMORY_SYSTEM_MMU, 4>(
                ic, (high ? otherVirtual : kVirtual) + 0x100, true, &fault,
                instruction, decoded)));
            EXPECT_EQ(instruction, high ? 0xe3a00002u : 0xe3a00001u);
        }
        std::free(ic);
    }

    TEST_F(PxaMmuTest, WarmInstructionCacheStillChecksPrivilegeAndDomain) {
        SetSection(1);
        mmuSetDomainCfg(mmu, 1u << (2 * kDomain));
        Put32(kPhysical, 0xe1a00000);  // MOV r0, r0
        auto* ic = icacheInit(mem, mmu);
        uint_fast8_t fault = 0;
        uint32_t instruction = 0, decoded = 0;
        EXPECT_TRUE((icacheFetch<ARM_MEMORY_SYSTEM_MMU, 4>(ic, kVirtual, true, &fault,
                                                           instruction, decoded)));
        EXPECT_EQ(instruction, 0xe1a00000u);
        EXPECT_FALSE((icacheFetch<ARM_MEMORY_SYSTEM_MMU, 4>(ic, kVirtual, false, &fault,
                                                            instruction, decoded)));
        EXPECT_EQ(fault, 0x3d);
        mmuSetDomainCfg(mmu, 0);
        EXPECT_FALSE((icacheFetch<ARM_MEMORY_SYSTEM_MMU, 4>(ic, kVirtual, true, &fault,
                                                            instruction, decoded)));
        EXPECT_EQ(fault, 0x39);
        std::free(ic);
    }
}  // namespace
