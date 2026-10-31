//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_PwrClk.h"

#include <cstdlib>
#include <cstring>

#include "SoC.h"
#include "cputil.h"
#include "pxa_IC.h"
#include "pxa_GPIO.h"
#include "savestate/savestateAll.h"

#define PXA_CLOCK_MANAGER_BASE 0x41300000UL
#define PXA_CLOCK_MANAGER_SIZE 0x00001000UL

#define PXA_POWER_MANAGER_BASE 0x40F00000UL
#define PXA_POWER_MANAGER_SIZE 0x00000180UL

#define SAVESTATE_VERSION 5

struct PxaPwrClk {
    struct ArmCpu *cpu;
    class SoC *soc;
    struct PxaIc *ic;
    struct PxaGpio *gpio;
    uint32_t CCCR, CKEN, OSCR;  // clocks manager regs
    // power mgr common between 255 and 270
    uint32_t PMCR, PSSR, PSPR, PWER, PRER, PFER, PEDR, PCFR, PGSR[4], RCSR, PMFW;
    // power mgr 270 only
    uint32_t PSTR, PVCR, PUCR, PKWR, PKSR, PCMD[32];
    bool turbo, isPXA270;
    uint32_t pmnc, ccnt, inten, flag, evtsel, pmn[4];
    uint8_t pmuDivider;
    uint8_t lowPowerMode;
    bool sleepResetPending;
    bool sleepReceiverHold;
    PxaPowerInputs inputs;

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version) {
        chunkHelper.Do32(CCCR)
            .Do32(CKEN)
            .Do32(OSCR)
            .Do32(PMCR)
            .Do32(PSSR)
            .Do32(PSPR)
            .Do32(PWER)
            .Do32(PRER)
            .Do32(PFER)
            .Do32(PEDR)
            .Do32(PCFR)
            .DoBuffer32(PGSR, sizeof(PGSR) >> 2)
            .Do32(RCSR)
            .Do32(PMFW)
            .DoBool(turbo);
        if (version >= 1)
            chunkHelper.Do32(PSTR).Do32(PVCR).Do32(PUCR).Do32(PKWR).Do32(PKSR)
                .DoBuffer32(PCMD, sizeof(PCMD) >> 2);
        if (version >= 2)
            chunkHelper.Do32(pmnc).Do32(ccnt).Do32(inten).Do32(flag).Do32(evtsel)
                .DoBuffer32(pmn, 4).Do8(pmuDivider);
        if (version >= 3) chunkHelper.Do8(lowPowerMode).DoBool(sleepResetPending);
        if (version >= 4) chunkHelper.DoBool(sleepReceiverHold);
        if (version >= 5)
            chunkHelper.Do64(inputs.deadline).Do8(inputs.gpioPhase).Do8(inputs.faults)
                .Do8(inputs.handledFaults).Do8(inputs.pendingFaults)
                .DoBool(inputs.gpioAsserted).DoBool(inputs.gpioArmed)
                .DoBool(inputs.suppliesStable).DoBool(inputs.frequencyChange)
                .DoBool(inputs.gpioResetPending).DoBool(inputs.gpioSleepOrigin)
                .DoBool(inputs.faultDeepSleep).DoBool(inputs.gpioLowPowerOrigin)
                .DoBool(inputs.vddWakeGuard);
    }
};

static void pxaPwrClkFaultIrq(struct PxaPwrClk *pc) {
    if (pc->ic) pxaIcPowerFault(pc->ic, pc->PMCR & 0x20);
}

static void pxaPwrClkQualifyGpio(struct PxaPwrClk *pc) {
    auto &in = pc->inputs;
    in.deadline = UINT64_MAX;
    in.gpioPhase = 0;
    if (!pc->isPXA270 || !(pc->PCFR & 0x10) || !in.gpioArmed || !in.gpioAsserted ||
        in.frequencyChange) return;
    const bool lowPower = pc->lowPowerMode >= 2;
    in.gpioLowPowerOrigin = lowPower;
    in.gpioSleepOrigin = pc->lowPowerMode == 3 || pc->lowPowerMode == 7;
    in.gpioPhase = lowPower ? 1 : 2;
    // EMTS 280002-006 Table 6-5: four cycles at 13 MHz.
    in.deadline = pc->soc->GetTime() + (lowPower ? 100000 : 308);
    cpuSetSlowPath(pc->cpu, SLOW_PATH_REASON_RESCHEDULE);
}

static void pxaPwrClkPmuIrq(struct PxaPwrClk *pc) {
    if (pc->ic) pxaIcInt(pc->ic, PXA_I_PMU, (pc->inten & pc->flag & 0x1f) != 0);
}

void pxaPwrClkSetGpio(struct PxaPwrClk *pc, struct PxaGpio *gpio) {
    pc->gpio = gpio;
    pxaGpioSetPowerManager(gpio, pc);
}

static uint32_t pxaPwrClkKeyboardLevels(struct PxaPwrClk *pc) {
    if (!pc->isPXA270 || !pc->gpio) return 0;
    // PKWR bit order and keyboard-input alternate functions: PXA27x manual
    // tables 3-28 and 24-2. Alternate-function masks use bit N for AFN.
    struct Pin { uint8_t number, altMask; };
    static constexpr Pin pins[] = {
        {13, 0x0c}, {16, 0x02}, {17, 0x02}, {34, 0x04}, {36, 0x08},
        {37, 0x08}, {38, 0x04}, {39, 0x02}, {90, 0x02}, {91, 0x02},
        {93, 0x02}, {94, 0x02}, {95, 0x0a}, {96, 0x02}, {97, 0x0a},
        {98, 0x0a}, {99, 0x0a}, {100, 0x02}, {101, 0x02}, {102, 0x02},
    };
    uint32_t detected = 0;
    for (unsigned i = 0; i < sizeof(pins) / sizeof(*pins); ++i) {
        if ((pc->PKWR & (1u << i)) &&
            pxaGpioHighInputWithAlt(pc->gpio, pins[i].number, pins[i].altMask))
            detected |= 1u << i;
    }
    return detected;
}

void pxaPwrClkCheckKeyboardWake(struct PxaPwrClk *pc) {
    if (!pc->soc || !pc->soc->IsSleeping()) return;
    if (pc->lowPowerMode == 1 || pc->lowPowerMode == 7) return;
    const uint32_t detected = pxaPwrClkKeyboardLevels(pc);
    if (!detected) return;
    pc->PKSR |= detected;
    pc->soc->Wakeup(PXA_I_KEYPAD);
}

void pxaPwrClkRtcMatch(struct PxaPwrClk *pc) {
    if (!pc->soc || !pc->soc->IsSleeping() || pc->inputs.faultDeepSleep ||
        !(pc->PWER & (1u << 31))) return;
    if (pc->lowPowerMode == 1) return;
    pc->PEDR |= 1u << 31;
    pc->soc->Wakeup(PXA_I_RTC_ALM);
}

void pxaPwrClkPiInterrupt(struct PxaPwrClk *pc, uint8_t source) {
    if (!pc->isPXA270 || !pc->soc || !pc->soc->IsSleeping() ||
        (pc->lowPowerMode != 2 && pc->lowPowerMode != 3) || !(pc->PWER & (1u << 30)) ||
        ((pxaPwrClkLowPowerConfig(pc) >> 2) & 3) != 2)
        return;
    if ((source < PXA_I_TIMR0 || source > PXA_I_TIMR3) &&
        source != PXA_I_TIMR4_11 && source != PXA_I_PWR_I2C)
        return;
    pc->PEDR |= 1u << 30;
    pc->soc->Wakeup(source);
}

void pxaPwrClkGpioEdge(struct PxaPwrClk *pc, uint32_t pin, bool rising) {
    if (!pc->isPXA270) return;
    if (pin == 1 && (pc->PCFR & 0x10)) return;
    if (pc->inputs.faultDeepSleep && pin != 0 && pin != 1) return;
    // The card detector also operates while the processor is awake, and its
    // status toggles on either edge independently of wake enable.
    if (pin == 116 && (pc->PUCR & 1)) pc->PUCR ^= 0x20;
    if (!pc->soc || !pc->soc->IsSleeping()) return;
    if (pc->lowPowerMode == 1 || (pc->lowPowerMode == 7 && pin != 0 && pin != 1 && pin != 3))
        return;
    const uint32_t keyboard = rising && pc->lowPowerMode != 7 ? pxaPwrClkKeyboardLevels(pc) : 0;
    pc->PKSR |= keyboard;
    uint32_t wakeBit = 0;
    if (pin == 35) wakeBit = 1u << 24;
    else if (pin < 16 && ((0xfe1bu >> pin) & 1)) wakeBit = 1u << pin;

    if (wakeBit) {
        if (!(pc->PWER & wakeBit) || !((rising ? pc->PRER : pc->PFER) & wakeBit)) wakeBit = 0;
    } else {
        const uint32_t mux3 = (pc->PWER >> 19) & 3, mux2 = (pc->PWER >> 16) & 7;
        if (pin == 83 && rising && (pc->PWER & (1u << 25)))
            wakeBit = 1u << 25;
        else if (pin == 116 && (pc->PUCR & 1) && (pc->PWER & (1u << 23)))
            wakeBit = 1u << 23;
        else if ((pin == 31 && mux3 == 1) || (pin == 113 && mux3 == 2))
            wakeBit = 1u << 20;
        else if ((pin == 38 && mux2 == 1) || (pin == 53 && mux2 == 2) ||
                 (pin == 40 && mux2 == 3) || (pin == 36 && mux2 == 4))
            wakeBit = 1u << 17;
    }
    if (!wakeBit && !keyboard) return;
    pc->PEDR |= wakeBit;
    pc->soc->Wakeup(PXA_I_GPIO_all);
}

void pxaPwrClkAccountInstruction(struct PxaPwrClk *pc) {
    if (!(pc->pmnc & 1)) return;
    bool irqChanged = false;
    if (!(pc->pmnc & 8) || ++pc->pmuDivider == 64) {
        pc->pmuDivider = 0;
        if (++pc->ccnt == 0) { pc->flag |= 1; irqChanged = true; }
    }
    for (unsigned i = 0; i < 4; ++i) {
        // Event 7 counts executed instructions. Other events need hardware
        // cache, pipeline and branch instrumentation that this core lacks.
        if (((pc->evtsel >> (i * 8)) & 0xff) == 7 && ++pc->pmn[i] == 0) {
            pc->flag |= 2u << i;
            irqChanged = true;
        }
    }
    if (irqChanged) pxaPwrClkPmuIrq(pc);
}

static bool pxaPwrClkPmuAccess(struct PxaPwrClk *pc, bool read, uint8_t CRn, uint8_t CRm,
                               uint32_t &value) {
    if (CRm == 2 && CRn < 4) {
        if (read) value = pc->pmn[CRn];
        else pc->pmn[CRn] = value;
        return true;
    }
    if (CRm != 1) return false;
    switch (CRn) {
        case 0:
            if (read) value = 0x14000000u | pc->pmnc;
            else {
                if (value & 2) memset(pc->pmn, 0, sizeof(pc->pmn));
                if (value & 4) { pc->ccnt = 0; pc->pmuDivider = 0; }
                pc->pmnc = value & 9;
                cpuSetPmuEnabled(pc->cpu, pc->pmnc & 1);
            }
            return true;
        case 1:
            if (read) value = pc->ccnt;
            else pc->ccnt = value;
            return true;
        case 4:
            if (read) value = pc->inten;
            else { pc->inten = value & 0x1f; pxaPwrClkPmuIrq(pc); }
            return true;
        case 5:
            if (read) value = pc->flag;
            else { pc->flag &= ~(value & 0x1f); pxaPwrClkPmuIrq(pc); }
            return true;
        case 8:
            if (read) value = pc->evtsel;
            else pc->evtsel = value;
            return true;
        default:
            return false;
    }
}

static bool pxaPwrClkPrvCoproc7regXferFunc(struct ArmCpu *cpu, void *userData, bool two, bool read,
                                           uint8_t op1, uint8_t Rx, uint8_t CRn, uint8_t CRm,
                                           uint8_t op2) {
    // PSFS read?
    // real hardware ignors CRm if CRn is 4, so do we
    if (read && !two && !op1 && !op2 && CRn == 4) {
        cpuSetReg(cpu, Rx, 0);

        return true;
    }

    return false;
}

static bool pxaPwrClkPrvCoproc14regXferFunc(struct ArmCpu *cpu, void *userData, bool two, bool read,
                                            uint8_t op1, uint8_t Rx, uint8_t CRn, uint8_t CRm,
                                            uint8_t op2) {
    struct PxaPwrClk *pc = (struct PxaPwrClk *)userData;
    uint32_t val = 0;

    if (!read) val = cpuGetRegExternal(cpu, Rx);

    if (pc->isPXA270 && !two && op1 == 0 && op2 == 0 &&
        pxaPwrClkPmuAccess(pc, read, CRn, CRm, val)) goto success;

    if (CRm == 0 && op1 == 0 && !two) {
        switch (CRn) {
            case 6:
                if (op2 != 0) break;
                if (read)
                    val = 0;
                else {
                    pc->turbo = (val & 1) != 0;
                    if (val & 2)
                        fprintf(stderr, "Set speed mode (CCCR + cp14 reg6) to 0x%08lx 0x%08lx\n",
                                (unsigned long)pc->CCCR, (unsigned long)val);
                }
                goto success;

            case 7:
                if (read)
                    val = 0;
                else if (pc->isPXA270 && op2 == 0) {
                    // VC is independent of M; 8 requests a voltage change,
                    // whereas deep idle is M=1 with CCCR.CPDIS set.
                    const uint8_t mode = val & 7;
                    if (mode == 1 || mode == 2 || mode == 3 || mode == 7) {
                        pc->lowPowerMode = mode;
                        pxaPwrClkQualifyGpio(pc);
                        if (mode == 2) pc->PSSR |= 0x48;
                        if (mode == 3) pc->PSSR |= 0x61;
                        if (mode == 7) pc->PSSR = (pc->PSSR | 0x20) & ~0x10u;
                        if (mode == 3 || mode == 7) pc->sleepReceiverHold = true;
                        if ((mode == 2 || mode == 3) && !(pc->PCFR & 0x4000))
                            pc->PSSR |= 0x10;
                        pxaGpioEnterLowPower(pc->gpio, mode, pc->PGSR);
                        pc->soc->Sleep();
                        if (!pc->soc->IsSleeping() && pc->lowPowerMode == mode)
                            pc->lowPowerMode = 0;
                    }
                } else if (val == 1 && op2 == 0) {
                    pc->soc->Sleep();
                } else if (val == 3 && op2 == 0) {
                    // pretend we woke up
                    pc->RCSR |= 4;
                    cpuReset(pc->cpu, 0);
                } else if (op2 == 0) {
                    fprintf(stderr,
                            "Someone tried to set processor power mode (cp14 reg7) to 0x%08lx\n",
                            (unsigned long)val);
                }
                goto success;

            case 10:  // notifies debugger about shit. if no debugger we just continue
                if (op2 != 0) break;
                if (read) val = 0;
                goto success;
        }
    }

    return false;

success:

    if (read) cpuSetReg(cpu, Rx, val);

    return true;
}

static bool pxaPwrClkPrvClockMgrMemAccessF(void *userData, uint32_t pa, uint8_t size, bool write,
                                           void *buf) {
    struct PxaPwrClk *pc = (struct PxaPwrClk *)userData;
    uint32_t val = 0;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    pa = (pa - PXA_CLOCK_MANAGER_BASE) >> 2;

    if (write) val = *(uint32_t *)buf;

    switch (pa) {
        case 0:  // CCCR
            if (write)
                pc->CCCR = val;
            else
                val = pc->CCCR;
            break;

        case 1:  // CKEN
            if (write)
                pc->CKEN = val;
            else
                val = pc->CKEN;
            break;

        case 2:  // OSCR
            if (!write) val = pc->OSCR;
            // no writing to this register
            break;
    }

    if (!write) *(uint32_t *)buf = val;

    return true;
}

static bool pxaPwrClkPrvPowerMgrMemAccessF(void *userData, uint32_t pa, uint_fast8_t size,
                                           bool write, void *buf) {
    struct PxaPwrClk *pc = (struct PxaPwrClk *)userData;
    uint32_t val = 0;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    pa = (pa - PXA_POWER_MANAGER_BASE) >> 2;

    if (write) val = *(uint32_t *)buf;

    switch (pa) {
        case 0x00 / 4:  // PMCR
            if (write) {
                if (pc->isPXA270) {
                    const uint32_t changed = (pc->PMCR ^ val) & 5;
                    pc->PMCR = ((pc->PMCR & 0x2a) & ~val) | (val & 0x15);
                    pc->inputs.handledFaults &= ~((changed & 1 ? 1 : 0) | (changed & 4 ? 2 : 0));
                    pxaPwrClkFaultIrq(pc);
                    cpuSetSlowPath(pc->cpu, SLOW_PATH_REASON_RESCHEDULE);
                } else pc->PMCR = val & 1;
            }
            else
                val = pc->PMCR;
            break;

        case 0x04 / 4:  // PSSR
            if (write) {
                pc->PSSR &= ~val;
                if (val & 0x20) pc->sleepReceiverHold = false;
                if (val & 0x10) pxaGpioReleaseHold(pc->gpio);
            } else
                val = pc->PSSR;
            break;

        case 0x08 / 4:  // PSPR
            if (write)
                pc->PSPR = val;
            else
                val = pc->PSPR;
            break;

        case 0x0c / 4:  // PWER
            if (write)
                pc->PWER = val & (pc->isPXA270 ? 0xdf9ffe1b : 0xf000ffff);
            else
                val = pc->PWER;
            break;

        case 0x10 / 4:  // PRER
            if (write)
                pc->PRER = val & (pc->isPXA270 ? 0x0100fe1b : 0x0000ffff);
            else
                val = pc->PRER;
            break;

        case 0x14 / 4:  // PFER
            if (write)
                pc->PFER = val & (pc->isPXA270 ? 0x0100fe1b : 0x0000ffff);
            else
                val = pc->PFER;
            break;

        case 0x18 / 4:  // PEDR
            if (write)
                pc->PEDR &= ~val;
            else
                val = pc->PEDR;
            break;

        case 0x1c / 4:  // PCFR
            if (write) {
                const uint32_t previous = pc->PCFR;
                pc->PCFR = val & (pc->isPXA270 ? 0xdcd7 : 0x0007);
                // A reset source must be explicitly reconfigured after firing.
                pc->inputs.gpioArmed = true;
                pxaPwrClkQualifyGpio(pc);
                if ((previous ^ pc->PCFR) & 0x10) pxaGpioResetInputChanged(pc->gpio);
            }
            else
                val = pc->PCFR;
            break;

        case 0x2c / 4:  // PGSR[3]
            if (!pc->isPXA270) return false;
            val &= 0x01ffffff;
            // fallthrough
        case 0x28 / 4:  // PGSR[2]
        case 0x24 / 4:  // PGSR[1]
        case 0x20 / 4:  // PGSR[0]
            if (write)
                pc->PGSR[pa - 0x20 / 4] = val;
            else
                val = pc->PGSR[pa - 0x20 / 4];
            break;

        case 0x30 / 4:  // RCSR
            if (write)
                pc->RCSR &= ~val;
            else
                val = pc->RCSR;
            break;

        case 0x34 / 4:  // PMFW (pxa255) / PSLR (pxa270)
            if (write)
                pc->PMFW = val & (pc->isPXA270 ? 0xffd00f0c : 0x00000002);
            else
                val = pc->PMFW;
            break;

        case 0x38 / 4:  // PSTR
            if (!pc->isPXA270) return false;
            if (write)
                pc->PSTR = val & 0x00000f0c;
            else
                val = pc->PSTR;
            break;

        case 0x40 / 4:  // PVCR (we do not emulate the actual PM i2c bus)
            if (!pc->isPXA270) return false;
            if (write)
                pc->PVCR = val & 0x01f04fff;
            else
                val = pc->PVCR;
            break;

        case 0x4c / 4:  // PUCR
            if (!pc->isPXA270) return false;
            if (write)
                pc->PUCR = val & 0x0000002d;
            else
                val = pc->PUCR;
            break;

        case 0x50 / 4:  // PKWR
            if (!pc->isPXA270) return false;
            if (write)
                pc->PKWR = val & 0x000fffff;
            else
                val = pc->PKWR;
            break;

        case 0x54 / 4:  // PKSR
            if (!pc->isPXA270) return false;
            if (write)
                pc->PKSR &= ~val;
            else
                val = pc->PKSR;
            break;

        case 0x80 / 4 ... 0xfc / 4:
            if (!pc->isPXA270) return false;
            if (write)
                pc->PCMD[pa - 0x80 / 4] = val & 0x00001fff;
            else
                val = pc->PCMD[pa - 0x80 / 4];
            break;

        default:
            return false;
    }

    if (!write) *(uint32_t *)buf = val;

    return true;
}

struct PxaPwrClk *pxaPwrClkInit(struct ArmCpu *cpu, struct ArmMem *physMem, class SoC *soc,
                                bool isPXA270, struct PxaIc *ic) {
    struct PxaPwrClk *pc = (struct PxaPwrClk *)malloc(sizeof(*pc));
    struct ArmCoprocessor cp14 = {
        .regXfer = pxaPwrClkPrvCoproc14regXferFunc,
        .dataProcessing = nullptr,
        .memAccess = nullptr,
        .twoRegF = nullptr,
        .userData = pc,
    };
    struct ArmCoprocessor cp7 = {
        .regXfer = pxaPwrClkPrvCoproc7regXferFunc,
        .dataProcessing = nullptr,
        .memAccess = nullptr,
        .twoRegF = nullptr,
        .userData = pc,
    };

    if (!pc) ERR("cannot alloc PWRCLKMGR");

    memset(pc, 0, sizeof(*pc));

    pc->cpu = cpu;
    pc->isPXA270 = isPXA270;
    pc->soc = soc;
    pc->ic = ic;
    if (isPXA270) cpuAttachPmu(cpu, pc);

    pxaPwrClkReset(pc);

    cpuCoprocessorRegister(cpu, 14, &cp14);
    cpuCoprocessorRegister(cpu, 7, &cp7);

    if (!memRegionAdd(physMem, PXA_CLOCK_MANAGER_BASE, PXA_CLOCK_MANAGER_SIZE,
                      pxaPwrClkPrvClockMgrMemAccessF, pc))
        ERR("cannot add CLKMGR to MEM\n");

    if (!memRegionAdd(physMem, PXA_POWER_MANAGER_BASE, PXA_POWER_MANAGER_SIZE,
                      pxaPwrClkPrvPowerMgrMemAccessF, pc))
        ERR("cannot add PWRMGR to MEM\n");

    return pc;
}

void pxaPwrClkReset(struct PxaPwrClk *pc) {
    pc->inputs = {};
    pc->CCCR = 0x00000122UL;  // set CCCR to almost default value (we use mult 32 not 27)
    pc->CKEN = 0x000179EFUL;  // set CKEN to default value
    pc->OSCR = 0x00000003UL;  // 32KHz oscillator on and stable
    pc->PMCR = 0;
    pc->PSSR = 0x20;
    pc->PWER = 0x03;
    pc->PRER = 0x03;
    pc->PFER = 0x03;
    pc->PEDR = 0;
    pc->PCFR = 0;
    for (size_t i = 0; i < 4; i++) pc->PGSR[i] = 0;
    pc->RCSR = 0;
    pc->PMFW = pc->isPXA270 ? 0xcc000000 : 0x00000000;
    pc->PSTR = 0;
    pc->PVCR = 0;
    pc->PUCR = 0;
    pc->PKWR = 0;
    pc->PKSR = 0;
    for (size_t i = 0; i < 32; i++) pc->PCMD[i] = 0;
    pc->pmnc = pc->ccnt = pc->inten = pc->flag = pc->pmuDivider = 0;
    pc->lowPowerMode = 0;
    pc->sleepResetPending = false;
    pc->sleepReceiverHold = false;
    pc->evtsel = 0xffffffffu;
    memset(pc->pmn, 0, sizeof(pc->pmn));
    cpuSetPmuEnabled(pc->cpu, false);
    pxaPwrClkPmuIrq(pc);
    pxaPwrClkFaultIrq(pc);

    // pretend we just power-no-resetted
    pc->RCSR |= 1;
}

uint32_t pxaPwrClkResetStatus(struct PxaPwrClk *pc) { return pc->RCSR; }

void pxaPwrClkSetResetStatus(struct PxaPwrClk *pc, uint32_t status) { pc->RCSR = status & 0xf; }

uint8_t pxaPwrClkLowPowerMode(const struct PxaPwrClk *pc) { return pc->lowPowerMode; }

uint32_t pxaPwrClkLowPowerConfig(const struct PxaPwrClk *pc) {
    const uint32_t config = pc->lowPowerMode == 2 ? pc->PSTR : pc->PMFW;
    return pc->inputs.faultDeepSleep ? config & ~0x0f0cu : config;
}

uint8_t pxaPwrClkWake(struct PxaPwrClk *pc) {
    const uint8_t mode = pc->lowPowerMode;
    if (mode >= 2) pc->inputs.vddWakeGuard = !pc->inputs.suppliesStable;
    pc->lowPowerMode = 0;
    if (mode == 2) {
        pc->PSSR &= ~0x40u;
        if (pc->PCFR & 0x4000) {
            pc->PSSR &= ~0x10u;
            pxaGpioReleaseHold(pc->gpio);
        }
    } else if (mode == 3 || mode == 7) {
        pc->sleepResetPending = true;
    }
    return mode;
}

bool pxaPwrClkSleepResetPending(const struct PxaPwrClk *pc) { return pc->sleepResetPending; }

PxaPwrClkRetained pxaPwrClkCaptureRetained(const struct PxaPwrClk *pc) {
    PxaPwrClkRetained state{pc->CCCR, pc->CKEN, pc->OSCR, pc->PMCR, pc->PSSR, pc->PSPR,
                            pc->PWER, pc->PRER, pc->PFER, pc->PEDR, pc->PCFR,
                            pc->PMFW, pc->PSTR, pc->PUCR, pc->PKWR, pc->PKSR, pc->RCSR,
                            pc->PVCR, {}, pc->sleepReceiverHold, pc->turbo};
    memcpy(state.pcmd, pc->PCMD, sizeof(state.pcmd));
    return state;
}

void pxaPwrClkRestoreRetained(struct PxaPwrClk *pc, const PxaPwrClkRetained &state) {
    pc->CCCR = state.cccr; pc->CKEN = state.cken; pc->OSCR = state.oscc;
    pc->PMCR = state.pmcr; pc->PSSR = state.pssr; pc->PSPR = state.pspr; pc->PWER = state.pwer;
    pc->PRER = state.prer; pc->PFER = state.pfer; pc->PEDR = state.pedr;
    pc->PCFR = state.pcfr; pc->PMFW = state.pslr; pc->PSTR = state.pstr;
    pc->PUCR = state.pucr; pc->PKWR = state.pkwr; pc->PKSR = state.pksr; pc->RCSR = state.rcsr | 4u;
    pc->sleepReceiverHold = state.sleepReceiverHold;
    if ((state.pcfr & 0x40) && !pc->inputs.faultDeepSleep) {
        pc->PVCR = state.pvcr;
        memcpy(pc->PCMD, state.pcmd, sizeof(pc->PCMD));
    }
    if (pc->PCFR & 0x4000) pc->PSSR &= ~0x10u;
    pc->lowPowerMode = 0;
    pc->sleepResetPending = false;
    pc->inputs.faultDeepSleep = false;
    if (!(pc->PSSR & 0x10)) pxaGpioReleaseHold(pc->gpio);
    pxaPwrClkFaultIrq(pc);
}

bool pxaPwrClkGpioReceiversEnabled(const struct PxaPwrClk* pc) {
    return !pc->isPXA270 || !(pc->PSSR & 0x20) ||
           (pc->sleepReceiverHold && (pc->PCFR & 0x8000));
}

void pxaPwrClkRestoreLegacyGpioHold(struct PxaPwrClk* pc) {
    if (pc->isPXA270 && (pc->lowPowerMode == 2 || pc->lowPowerMode == 3))
        pxaGpioEnterLowPower(pc->gpio, pc->lowPowerMode, pc->PGSR);
}

void pxaPwrClkResetStandbyPi(struct PxaPwrClk *pc) {
    pc->PVCR = 0;
    memset(pc->PCMD, 0, sizeof(pc->PCMD));
}

bool pxaPwrClkGpioResetEnabled(const PxaPwrClk *pc) {
    return pc->isPXA270 && (pc->PCFR & 0x10);
}
bool pxaPwrClkGpioResetAsserted(const PxaPwrClk *pc) { return pc->inputs.gpioAsserted; }

void pxaPwrClkSetGpioReset(PxaPwrClk *pc, bool asserted) {
    if (pc->inputs.gpioAsserted == asserted) return;
    pc->inputs.gpioAsserted = asserted;
    if (pc->inputs.gpioPhase != 3) pxaPwrClkQualifyGpio(pc);
    cpuSetSlowPath(pc->cpu, SLOW_PATH_REASON_RESCHEDULE);
}
void pxaPwrClkSetFaultInputs(PxaPwrClk *pc, bool battery, bool vdd) {
    pc->inputs.faults = (battery ? 1 : 0) | (vdd ? 2 : 0);
    pc->inputs.handledFaults &= pc->inputs.faults;
    cpuSetSlowPath(pc->cpu, SLOW_PATH_REASON_RESCHEDULE);
}
void pxaPwrClkSetSuppliesStable(PxaPwrClk *pc, bool stable) {
    if (pc->inputs.suppliesStable == stable) return;
    pc->inputs.suppliesStable = stable;
    if (stable) pc->inputs.vddWakeGuard = false;
    if (pc->inputs.gpioPhase == 4 && stable) {
        pc->inputs.gpioPhase = 2;
        pc->inputs.deadline = pc->soc->GetTime() + 1000001;
    } else if (pc->inputs.gpioPhase == 2 && !stable && pc->inputs.gpioLowPowerOrigin) {
        pc->inputs.gpioPhase = 4;
        pc->inputs.deadline = UINT64_MAX;
    }
    cpuSetSlowPath(pc->cpu, SLOW_PATH_REASON_RESCHEDULE);
}
void pxaPwrClkSetFrequencyChange(PxaPwrClk *pc, bool active) {
    if (pc->inputs.frequencyChange == active) return;
    pc->inputs.frequencyChange = active;
    if (pc->inputs.gpioPhase != 3) pxaPwrClkQualifyGpio(pc);
}
uint64_t pxaPwrClkNextInputEvent(const PxaPwrClk *pc) { return pc->inputs.deadline; }
bool pxaPwrClkCpuHeld(const PxaPwrClk *pc) { return pc->inputs.gpioPhase == 3; }
bool pxaPwrClkCanWake(const PxaPwrClk *pc) {
    if (!pc->isPXA270) return true;
    if (pc->lowPowerMode != 7) return true;
    return !(pc->inputs.faults & 1) && pc->inputs.suppliesStable &&
           (!(pc->inputs.faults & 2) || (pc->PMFW & 0x400000));
}
PxaPowerInputs pxaPwrClkCaptureInputs(const PxaPwrClk *pc) { return pc->inputs; }
void pxaPwrClkRestoreInputs(PxaPwrClk *pc, PxaPowerInputs state, uint64_t oldTime) {
    if (state.deadline != UINT64_MAX)
        state.deadline = pc->soc->GetTime() + (state.deadline > oldTime ? state.deadline - oldTime : 0);
    pc->inputs = state;
}
void pxaPwrClkRestoreGpioReset(PxaPwrClk *pc, const PxaPwrClkRetained &state) {
    pc->CCCR = state.cccr;
    pc->CKEN = state.cken;
    pc->OSCR = state.oscc;
    pc->turbo = state.turbo;
    // GPR_EN and GP_ROD survive this reset class (§3.8.1.8). The
    // source is disarmed until explicitly configured again (EMTS note 1).
    pc->PCFR = state.pcfr & 0x1010;
    pc->RCSR = state.rcsr | 8 | (pc->inputs.gpioSleepOrigin ? 4 : 0);
    pc->inputs.gpioResetPending = false;
    pc->inputs.handledFaults = pc->inputs.pendingFaults = 0;
    pc->inputs.faultDeepSleep = false;
    pc->inputs.gpioArmed = false;
    if (pc->inputs.gpioLowPowerOrigin && pc->inputs.gpioAsserted) pc->PCFR &= ~0x10u;
}

static void pxaPwrClkFaultDeepSleep(PxaPwrClk *pc, uint8_t faults) {
    pc->PSSR |= ((faults & 1) ? 2 : 0) | ((faults & 2) ? 4 : 0);
    pc->PSSR = (pc->PSSR | 0x20) & ~0x10u;
    pc->inputs.faultDeepSleep = true;
    pc->inputs.pendingFaults = 0;
    pc->inputs.handledFaults |= faults;
    pc->PWER = pc->PRER = pc->PFER = 3;
    pc->PKWR = pc->PKSR = pc->PEDR = 0;
    pc->lowPowerMode = 7;
    pc->sleepReceiverHold = true;
    pxaGpioEnterLowPower(pc->gpio, 7, pc->PGSR);
    // Sleep() normally ignores a repeated request; force the SoC entry hook
    // when transitioning from another sleeping mode via a wake first.
    if (pc->soc->IsSleeping()) {
        // OnWakeup must see the old mode to avoid a spurious sleep-exit reset.
        pc->lowPowerMode = 1;
        pc->soc->Wakeup(PXA_I_PWR_I2C);
        pc->lowPowerMode = 7;
    }
    pc->sleepResetPending = false;
    pc->soc->Sleep();
}

void pxaPwrClkProcessInputs(PxaPwrClk *pc) {
    if (!pc->isPXA270) return;
    auto &in = pc->inputs;
    const uint64_t now = pc->soc->GetTime();
    if (in.gpioPhase == 3) {
        if (in.deadline <= now) in.deadline = UINT64_MAX;
        if ((!in.gpioAsserted || in.gpioLowPowerOrigin) && in.deadline == UINT64_MAX)
            in.gpioPhase = 0;
        if (in.gpioPhase == 3) return; // fault pins are ignored during reset
    }
    if (in.deadline <= now) {
        const uint64_t deadline = in.deadline;
        in.deadline = UINT64_MAX;
        if (in.gpioPhase == 1) {
            pc->soc->Wakeup(PXA_I_GPIO_1);
            if (pc->soc->IsSleeping()) {
                // A physical power fault can inhibit deep-sleep exit.
                in.deadline = now + 100000;
                return;
            }
            in.gpioPhase = in.suppliesStable ? 2 : 4;
            if (in.suppliesStable) in.deadline = deadline + 1000001;
        } else if (in.gpioPhase == 2 && in.gpioAsserted) {
            in.gpioPhase = 3;
            in.gpioResetPending = true;
            in.deadline = now + 230; // minimum reset pulse, independent of input release
            return;
        }
    }
    uint8_t active = in.faults;
    // VDD is not sampled while deep sleep is established; it is checked
    // separately on attempted wake. IVF also masks it during ordinary sleep.
    if (pc->lowPowerMode == 7 || (pc->lowPowerMode == 3 && (pc->PMFW & 0x400000)))
        active &= ~2;
    if (in.vddWakeGuard) active &= ~2;
    // A fault handler may enter deep sleep with IDAE still enabled. The
    // physical fault still imposes the restricted wake/retention policy.
    const uint8_t entryFaults = active | (in.faults & in.handledFaults);
    if (entryFaults && pc->lowPowerMode == 7 && !in.faultDeepSleep) {
        pxaPwrClkFaultDeepSleep(pc, entryFaults);
        return;
    }
    const uint8_t fresh = active & ~in.handledFaults;
    if (fresh) {
        const uint8_t enabled = (pc->PMCR & 1 ? 1 : 0) | (pc->PMCR & 4 ? 2 : 0);
        if ((active & ~enabled) || pc->lowPowerMode == 7) {
            pxaPwrClkFaultDeepSleep(pc, active);
            return;
        }
        in.handledFaults |= fresh;
        in.pendingFaults |= fresh;
        if (pc->soc->IsSleeping()) pc->soc->Wakeup(PXA_I_PWR_I2C);
    }
    if (in.pendingFaults && !pc->sleepResetPending && !pc->soc->IsSleeping()) {
        pc->PMCR |= (in.pendingFaults & 1 ? 2 : 0) | (in.pendingFaults & 2 ? 8 : 0);
        in.pendingFaults = 0;
        if (pc->PMCR & 0x10) {
            pc->PMCR |= 0x20;
            pxaPwrClkFaultIrq(pc);
        } else cpuRaiseImpreciseAbort(pc->cpu);
    }
}

template <typename T>
void pxaPwrClkSave(struct PxaPwrClk *pc, T &savestate) {
    auto chunk = savestate.GetChunk(ChunkType::pxaPwrClk, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    pc->DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void pxaPwrClkLoad(struct PxaPwrClk *pc, T &loader) {
    uint32_t version;
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaPwrClk, SAVESTATE_VERSION,
                                       "pxa power / clock CP", version);
    if (!chunk) return;

    if (version == 0) {
        pc->PSTR = pc->PVCR = pc->PUCR = pc->PKWR = pc->PKSR = 0;
        memset(pc->PCMD, 0, sizeof(pc->PCMD));
    }
    if (version < 2) {
        pc->pmnc = pc->ccnt = pc->inten = pc->flag = pc->pmuDivider = 0;
        pc->evtsel = 0xffffffffu;
        memset(pc->pmn, 0, sizeof(pc->pmn));
    }
    if (version < 5) pc->inputs = {};
    if (version < 3) { pc->lowPowerMode = 0; pc->sleepResetPending = false; }
    LoadChunkHelper helper(*chunk);
    pc->DoSaveLoad(helper, version);
    if (version < 4)
        pc->sleepReceiverHold = (pc->lowPowerMode == 3 || pc->lowPowerMode == 7 ||
                                 pc->sleepResetPending || (pc->RCSR & 4)) && (pc->PSSR & 0x20);
    cpuSetPmuEnabled(pc->cpu, pc->isPXA270 && (pc->pmnc & 1));
    pxaPwrClkPmuIrq(pc);
}

template void pxaPwrClkSave<Savestate<ChunkType>>(PxaPwrClk *pc, Savestate<ChunkType> &savestate);
template void pxaPwrClkSave<SavestateProbe<ChunkType>>(PxaPwrClk *pc,
                                                       SavestateProbe<ChunkType> &savestate);
template void pxaPwrClkLoad<SavestateLoader<ChunkType>>(PxaPwrClk *pc,
                                                        SavestateLoader<ChunkType> &loader);
