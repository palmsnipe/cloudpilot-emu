#include "syscall_dispatch.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <utility>

#include "CPU.h"
#include "SoC.h"
#include "cputil.h"
#include "memcpy.h"
#include "nand.h"
#include "pace.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "syscall.h"
#include "syscall_68k.h"
#include "system_state.h"

#define MAX_NEST_LEVEL 4
#define INJECTED_CALL_IPS 100000000ull
#define INJECTED_CALL_TIMEOUT_SEC 4

#define PREPARE_INJECTED_CALL_IPS 50000000ull
#define PREPARE_INJECTED_CALL_TIMEOUT_SEC 1
#define PREPARE_KEYBOARD_PACE_CALL_MAX_CYCLES 5000000ull

#define INSTRUCTION_M68K_TRAP0 0x4E40

struct ScratchState {
    enum class Type { full, pace, minimal };

    void Load(SavestateLoader<ChunkType>& loader) {
        switch (type) {
            case Type::full:
                cpuFinishInjectedCall(cpu, loader);
                break;

            case Type::pace:
                paceLoad(loader);
                [[fallthrough]];

            case Type::minimal:
                cpuSetReg(cpu, 14, lr);
                cpuSetReg(cpu, 15, pc);
                cpuClearSlowPath(cpu, SLOW_PATH_REASON_INJECTED_CALL_DONE);
                cpuSetSlowPath(cpu, slowPathInjectedCallDone);
                cpuSetModePace(cpu, modePace);
                cpuSetCurInstrPC(cpu, curInstrPC);
                break;
        }
    }

    template <typename T>
    void Save(T& savestate) {
        cpuPrepareInjectedCall(cpu, savestate);
    }

    void Save(Type type) {
        this->type = type;

        savestate.Save(*this);

        if (type == Type::pace || type == Type::minimal) {
            const uint32_t* registers = cpuGetRegisters(cpu);
            lr = registers[14];
            pc = registers[15] + (cpuIsThumb(cpu) ? 1 : 0);

            slowPathInjectedCallDone =
                cpuGetSlowPathReason(cpu) & SLOW_PATH_REASON_INJECTED_CALL_DONE;

            modePace = cpuIsModePace(cpu);
            curInstrPC = cpuGetCurInstrPC(cpu);
        }
    }

    void Restore() { loader.Load(savestate.GetBuffer(), savestate.GetSize(), *this); }

    Type type{Type::full};
    uint32_t lr, pc;
    uint32_t curInstrPC;
    uint32_t slowPathInjectedCallDone;
    bool modePace;

    Savestate<ChunkType> savestate;
    SavestateLoader<ChunkType> loader;
    ArmCpu* cpu;
};

struct SyscallDispatch {
    class SoC* soc;

    ScratchState scratchStates[MAX_NEST_LEVEL];
    size_t nestLevel{0};
    bool deadMansSwitch{false};
    bool nativeKeyPending{false};
    uint16_t nativeKey{0};
};

struct SyscallDispatch* initSyscallDispatch(SoC* soc) {
    struct SyscallDispatch* sd = new SyscallDispatch();

    sd->soc = soc;
    for (auto& scratchState : sd->scratchStates) scratchState.cpu = soc->GetCpu();

    return sd;
}

bool syscallDispatchInProgress(struct SyscallDispatch* sd) { return sd->nestLevel > 0; }

bool syscallDispatchM68kSupport(struct SyscallDispatch* sd) { return sd->soc->IsPacePatched(); }

bool syscallDispatchTryPrepare(struct SyscallDispatch* sd, uint64_t maxCycles) {
    if (!syscallDispatchM68kSupport(sd)) return false;
    if (sd->nestLevel > 0) ERR("syscallDispatchPrepare is only allowed on top level\n");

    return sd->soc->RunToPaceSyscall(SYSCALL_68K_EVT_GET_EVENT, maxCycles,
                                     PREPARE_INJECTED_CALL_IPS);
}

bool syscallDispatchPrepare(struct SyscallDispatch* sd) {
    return syscallDispatchTryPrepare(
        sd, PREPARE_INJECTED_CALL_TIMEOUT_SEC * PREPARE_INJECTED_CALL_IPS);
}

bool syscallDispatch_strncpy_toHost(struct SyscallDispatch* sd, void* dest, uint32_t src,
                                    size_t maxLen) {
    struct ArmCpu* cpu = sd->soc->GetCpu();
    memset(dest, 0, maxLen);

    for (size_t i = 0; i < maxLen; i++) {
        if (!cpuMemOpExternal(cpu, dest, src, 1, false)) return false;
        if (*(const char*)(dest) == '\0') break;

        dest = (char*)dest + 1;
        src++;
    }

    return true;
}

bool syscallDispatch_memcpy_fromHost(struct SyscallDispatch* sd, uint32_t dest, const void* src,
                                     size_t size) {
    struct ArmCpu* cpu = sd->soc->GetCpu();
    MemcpyResult memcpyResult;
    memcpy_hostToArm(dest, reinterpret_cast<const uint8_t*>(src), size, true, cpu, &memcpyResult);

    return memcpyResult.ok;
}

bool syscallDispatch_memcpy_toHost(struct SyscallDispatch* sd, void* dest, uint32_t src,
                                   size_t size) {
    struct ArmCpu* cpu = sd->soc->GetCpu();
    MemcpyResult memcpyResult;
    memcpy_armToHost(reinterpret_cast<uint8_t*>(dest), src, size, true, cpu, &memcpyResult);

    return memcpyResult.ok;
}

static size_t pushState(struct SyscallDispatch* sd, ScratchState::Type type) {
    if (sd->nestLevel >= MAX_NEST_LEVEL)
        ERR("unable to dispatch syscall: max nest level reached\n");

    const uint32_t nestLevel = sd->nestLevel++;
    sd->scratchStates[nestLevel].Save(type);

    return nestLevel;
}

static void popState(struct SyscallDispatch* sd, size_t nestLevel) {
    if (sd->nestLevel != nestLevel + 1) ERR("bad nest level\n");

    sd->scratchStates[nestLevel].Restore();
    sd->nestLevel--;
}

void syscallDispatchRegisterM68kStub(struct SyscallDispatch* sd, uint32_t trampoline,
                                     M68kStub stub) {
    M68kTrapHandler trapHandler = [=](struct ArmCpu* cpu, uint32_t address) -> bool {
        const uint32_t sp = paceGetAreg(7);
        const uint32_t returnAddress = paceGet32(sp);

        stub(cpu, sp + 4, [=]() { sd->deadMansSwitch = true; });

        paceSetAreg(7, sp + 4);
        paceSetPC(returnAddress);

        return true;
    };

    paceSet16(trampoline, INSTRUCTION_M68K_TRAP0);
    cpuAddM68kTrap0Handler(sd->soc->GetCpu(), trampoline, trapHandler);
}

void syscallDispatchUnregisterM68kStub(struct SyscallDispatch* sd, uint32_t trampoline) {
    cpuRemoveM68kTrap0Handler(sd->soc->GetCpu(), trampoline);
}

static bool executeInjectedCall(class SoC* soc, uint32_t flags) {
    struct ArmCpu* cpu = soc->GetCpu();

    if (flags & SC_EXECUTE_FULL) {
        if (soc->ExecuteInjected(INJECTED_CALL_TIMEOUT_SEC * INJECTED_CALL_IPS,
                                 INJECTED_CALL_IPS)) {
            return true;
        }
    } else {
        uint64_t cycles = 0;

        do {
            cycles += cpuCyclePure(cpu);
            if (cpuGetSlowPathReason(cpu) & SLOW_PATH_REASON_INJECTED_CALL_DONE) return true;
        } while (cycles < INJECTED_CALL_TIMEOUT_SEC * INJECTED_CALL_IPS);
    }

    return false;
}

static void executeInjectedSyscall(struct SyscallDispatch* sd, uint32_t flags, uint16_t syscall) {
    cpuStartInjectedSyscall(sd->soc->GetCpu(), syscall);

    if (!executeInjectedCall(sd->soc, flags)) {
        ERR("failed to execute injected call within time limit\n");
    }
}

static void executeInjectedSyscall68k(struct SyscallDispatch* sd, uint32_t flags,
                                      uint16_t syscall) {
    struct ArmCpu* cpu = sd->soc->GetCpu();
    struct NAND* nand = sd->soc->GetNand();
    bool deadMansSwitchSaved = sd->deadMansSwitch;

    cpuStartInjectedSyscall68k(cpu, syscall);

    while (true) {
        const uint32_t nandWriteCnt = nand ? nandGetWriteCnt(nand) : 0;
        sd->deadMansSwitch = false;

        if (executeInjectedCall(sd->soc, flags)) break;
        if (sd->deadMansSwitch || (nand && nandGetWriteCnt(nand) != nandWriteCnt)) continue;

        ERR("failed to execute injected call within time limit\n");
    }

    cpuFinishInjectedSyscall68k(cpu);

    sd->deadMansSwitch = deadMansSwitchSaved;
}

static ScratchState::Type nativeCallPushType(uint32_t flags) {
    return (flags & SC_EXECUTE_FULL) ? ScratchState::Type::full : ScratchState::Type::minimal;
}

uint32_t syscall_PrefGetPreference(struct SyscallDispatch* sd, uint32_t choice) {
    const size_t nestLevel = pushState(sd, ScratchState::Type::full);
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());
    registers[0] = choice;
    executeInjectedSyscall(sd, SC_EXECUTE_PURE, SYSCALL_PREF_GET_PREFERENCE);
    const uint32_t result = registers[0];
    popState(sd, nestLevel);
    return result;
}

uint32_t syscall_SysTicksPerSecond(struct SyscallDispatch* sd) {
    const size_t nestLevel = pushState(sd, ScratchState::Type::full);
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());
    executeInjectedSyscall(sd, SC_EXECUTE_PURE, SYSCALL_SYS_TICKS_PER_SECOND);
    const uint32_t result = registers[0];
    popState(sd, nestLevel);
    return result;
}

bool syscall_DmReadResource(struct SyscallDispatch* sd, uint32_t type, uint16_t id,
                            size_t maxSize, std::vector<uint8_t>& data) {
    const size_t nestLevel = pushState(sd, ScratchState::Type::full);
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());
    registers[0] = type;
    registers[1] = id;
    executeInjectedSyscall(sd, SC_EXECUTE_PURE, SYSCALL_DM_GET_RESOURCE);
    const uint32_t handle = registers[0];
    bool ok = false;
    if (handle) {
        registers[0] = handle;
        executeInjectedSyscall(sd, SC_EXECUTE_PURE, SYSCALL_MEM_HANDLE_LOCK);
        const uint32_t pointer = registers[0];
        registers[0] = handle;
        executeInjectedSyscall(sd, SC_EXECUTE_PURE, SYSCALL_MEM_HANDLE_SIZE);
        const uint32_t size = registers[0];
        if (pointer && size && size <= maxSize && size - 1 <= UINT32_MAX - pointer) {
            std::vector<uint8_t> copy(size);
            ok = syscallDispatch_memcpy_toHost(sd, copy.data(), pointer, size);
            if (ok) data = std::move(copy);
        }
        if (pointer) {
            registers[0] = handle;
            executeInjectedSyscall(sd, SC_EXECUTE_PURE, SYSCALL_MEM_HANDLE_UNLOCK);
        }
        registers[0] = handle;
        executeInjectedSyscall(sd, SC_EXECUTE_PURE, SYSCALL_DM_RELEASE_RESOURCE);
    }
    popState(sd, nestLevel);
    return ok;
}

uint16_t syscall_SysSetAutoOffTime(struct SyscallDispatch* sd, uint32_t flags, uint32_t timeout) {
    const size_t nestLevel = pushState(sd, nativeCallPushType(flags));
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());

    registers[0] = timeout;
    executeInjectedSyscall(sd, flags, SYSCALL_SYS_SET_AUTO_OFF_TIME);

    const uint16_t err = registers[0];
    popState(sd, nestLevel);

    return err;
}

uint16_t syscall_MemPtrNew(struct SyscallDispatch* sd, uint32_t flags, uint32_t size) {
    const size_t nestLevel = pushState(sd, nativeCallPushType(flags));
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());

    registers[0] = size;
    executeInjectedSyscall(sd, flags, SYSCALL_MEM_PTR_NEW);

    const uint16_t err = registers[0];
    popState(sd, nestLevel);

    return err;
}

uint16_t syscall_MemPtrFree(struct SyscallDispatch* sd, uint32_t flags, uint32_t ptr) {
    const size_t nestLevel = pushState(sd, nativeCallPushType(flags));
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());

    registers[0] = ptr;
    executeInjectedSyscall(sd, flags, SYSCALL_MEM_CHUNK_FREE);

    const uint16_t err = registers[0];
    popState(sd, nestLevel);

    return err;
}

uint16_t syscall_FtrGet(struct SyscallDispatch* sd, uint32_t flags, uint32_t creator,
                        uint16_t ftrNum, uint32_t valueP) {
    const size_t nestLevel = pushState(sd, nativeCallPushType(flags));
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());

    registers[0] = creator;
    registers[1] = ftrNum;
    registers[2] = valueP;
    executeInjectedSyscall(sd, flags, SYSCALL_FTR_GET);

    const uint16_t err = registers[0];
    popState(sd, nestLevel);

    return err;
}

uint16_t syscall_FtrSet(struct SyscallDispatch* sd, uint32_t flags, uint32_t creator,
                        uint16_t ftrNum, uint32_t value) {
    const size_t nestLevel = pushState(sd, nativeCallPushType(flags));
    uint32_t* registers = cpuGetRegisters(sd->soc->GetCpu());

    registers[0] = creator;
    registers[1] = ftrNum;
    registers[2] = value;
    executeInjectedSyscall(sd, flags, SYSCALL_FTR_SET);

    const uint16_t err = registers[0];
    popState(sd, nestLevel);

    return err;
}

static uint32_t syscall68k(struct SyscallDispatch* sd, uint32_t flags, uint16_t syscall,
                           bool returnPtr, std::function<void()> setupStack) {
    const size_t nestLevel = pushState(
        sd, (flags & SC_EXECUTE_FULL) ? ScratchState::Type::pace : ScratchState::Type::full);

    if (flags & SC_EXECUTE_FULL) sd->soc->SuspendTimerInterrupts(true);

    setupStack();
    executeInjectedSyscall68k(sd, flags, syscall);
    const uint32_t result = returnPtr ? paceGetAreg(0) : paceGetDreg(0);

    if (flags & SC_EXECUTE_FULL) sd->soc->SuspendTimerInterrupts(false);

    popState(sd, nestLevel);

    return result;
}

uint32_t syscall68k_SysGetOsVersionString(struct SyscallDispatch* sd, uint32_t flags) {
    return syscall68k(sd, flags, SYSCALL_68K_SYS_GET_OS_VERSION_STRING, true, []() {});
}

uint32_t syscall68k_MemPtrNew(struct SyscallDispatch* sd, uint32_t flags, uint32_t size) {
    return syscall68k(sd, flags, SYSCALL_68K_MEM_PTR_NEW, true, [=]() { pacePush32(size); });
}

uint16_t syscall68k_MemPtrFree(struct SyscallDispatch* sd, uint32_t flags, uint32_t memPtr) {
    return syscall68k(sd, flags, SYSCALL_68K_MEM_CHUNK_FREE, false, [=]() { pacePush32(memPtr); });
}

uint16_t syscall68k_MemNumCards(struct SyscallDispatch* sd, uint32_t flags) {
    return syscall68k(sd, flags, SYSCALL_68K_MEM_NUM_CARDS, false, []() {});
}

uint16_t syscall68k_ExgDBRead(struct SyscallDispatch* sd, uint32_t flags, uint32_t readProcP,
                              uint32_t deleteProcP, uint32_t userDataP, uint32_t dbIDP,
                              uint16_t cardNo, uint32_t needsResetP, bool keepDates) {
    return syscall68k(sd, flags, SYSCALL_68K_EXG_DB_READ, false, [=]() {
        pacePush8(keepDates);
        pacePush32(needsResetP);
        pacePush16(cardNo);
        pacePush32(dbIDP);
        pacePush32(userDataP);
        pacePush32(deleteProcP);
        pacePush32(readProcP);
    });
}

uint16_t syscall68k_ExgDBWrite(struct SyscallDispatch* sd, uint32_t flags, uint32_t writeProcP,
                               uint32_t userDataP, uint32_t nameP, uint32_t dbID, uint16_t cardNo) {
    return syscall68k(sd, flags, SYSCALL_68K_EXG_DB_WRITE, false, [=]() {
        pacePush16(cardNo);
        pacePush32(dbID);
        pacePush32(nameP);
        pacePush32(userDataP);
        pacePush32(writeProcP);
    });
}

uint16_t syscall68k_DmNumDatabases(struct SyscallDispatch* sd, uint32_t flags, uint16_t cardNo) {
    return syscall68k(sd, flags, SYSCALL_68K_DM_NUM_DATABASES, false,
                      [=]() { pacePush16(cardNo); });
}

uint32_t syscall68k_DmGetDatabase(struct SyscallDispatch* sd, uint32_t flags, uint16_t cardNo,
                                  uint16_t index) {
    return syscall68k(sd, flags, SYSCALL_68K_DM_GET_DATABASE, false, [=]() {
        pacePush16(index);
        pacePush16(cardNo);
    });
}

uint16_t syscall68k_DmDatabaseInfo(struct SyscallDispatch* sd, uint32_t flags, uint16_t cardNo,
                                   uint32_t dbId, uint32_t nameP, uint32_t attributesP,
                                   uint32_t versionP, uint32_t crDateP, uint32_t modDateP,
                                   uint32_t bcpUpDateP, uint32_t modNumP, uint32_t appInfoIDP,
                                   uint32_t sortInfoIDP, uint32_t typeP, uint32_t creatorP) {
    return syscall68k(sd, flags, SYSCALL_68K_DM_DATABASE_INFO, false, [=]() {
        pacePush32(creatorP);
        pacePush32(typeP);
        pacePush32(sortInfoIDP);
        pacePush32(appInfoIDP);
        pacePush32(modNumP);
        pacePush32(bcpUpDateP);
        pacePush32(modDateP);
        pacePush32(crDateP);
        pacePush32(versionP);
        pacePush32(attributesP);
        pacePush32(nameP);
        pacePush32(dbId);
        pacePush16(cardNo);
    });
}

uint16_t syscall68k_DmDatabaseProtect(struct SyscallDispatch* sd, uint32_t flags, uint16_t cardNo,
                                      uint32_t dbID, uint8_t protect) {
    return syscall68k(sd, flags, SYSCALL_68K_DM_DATABASE_PROTECT, false, [=]() {
        pacePush8(protect);
        pacePush32(dbID);
        pacePush16(cardNo);
    });
}

uint16_t syscall68k_DmDeleteDatabase(struct SyscallDispatch* sd, uint32_t flags, uint16_t cardNo,
                                     uint32_t dbID) {
    return syscall68k(sd, flags, SYSCALL_68K_DM_DELETE_DATABASE, false, [=]() {
        pacePush32(dbID);
        pacePush16(cardNo);
    });
}

uint32_t syscall68k_DmFindDatabase(struct SyscallDispatch* sd, uint32_t flags, uint16_t cardNo,
                                   uint32_t nameP) {
    return syscall68k(sd, flags, SYSCALL_68K_DM_FIND_DATABASE, false, [=]() {
        pacePush32(nameP);
        pacePush16(cardNo);
    });
}

uint16_t syscall68k_SysUIAppSwitch(struct SyscallDispatch* sd, uint32_t flags, uint16_t cardNo,
                                   uint32_t dbID, uint16_t cmd, uint32_t cmdPBP) {
    return syscall68k(sd, flags, SYSCALL_68K_SYS_UI_APP_SWITCH, false, [=]() {
        pacePush32(cmdPBP);
        pacePush16(cmd);
        pacePush32(dbID);
        pacePush16(cardNo);
    });
}

uint16_t syscall68k_EvtEnqueueKey(struct SyscallDispatch* sd, uint32_t flags, uint16_t ascii,
                                  uint16_t keycode, uint16_t modifiers) {
    return syscall68k(sd, flags, SYSCALL_68K_EVT_ENQUEUE_KEY, false, [=]() {
        pacePush16(modifiers);
        pacePush16(keycode);
        pacePush16(ascii);
    });
}

bool syscallDispatchEnqueueKey(struct SyscallDispatch* sd, uint16_t key) {
    if (sd->nestLevel > 0 ||
        !systemStateIsUiInitialized(sd->soc->GetSystemState()))
        return false;

    if (!cpuIsModePace(sd->soc->GetCpu())) {
        if (sd->nativeKeyPending) return false;
        sd->nativeKey = key;
        sd->nativeKeyPending = true;
        return true;
    }

    if (syscallDispatchM68kSupport(sd) &&
        syscallDispatchTryPrepare(sd, PREPARE_KEYBOARD_PACE_CALL_MAX_CYCLES)) {
        return syscall68k_EvtEnqueueKey(sd, SC_EXECUTE_FULL, key, 0, 0) == 0;
    }

    return false;
}

bool syscallDispatchTakeNativeKey(struct SyscallDispatch* sd, uint16_t* key) {
    if (!sd->nativeKeyPending || !key) return false;

    *key = sd->nativeKey;
    sd->nativeKeyPending = false;
    return true;
}

uint16_t syscall68k_SysGetOrientation(struct SyscallDispatch* sd, uint32_t flags) {
    return syscall68k(sd, flags, SYSCALL_68K_PINS_DISPATCH, false,
                      []() { paceSetDreg(2, SYSCALL_68K_PINS_GET_ORIENTATION_SELECTOR); });
}

uint32_t syscall68k_GetResourcePointer(struct SyscallDispatch* sd, uint32_t databaseType,
                                       uint32_t databaseCreator, uint32_t resourceType,
                                       uint16_t resourceId) {
    if (!syscallDispatchPrepare(sd)) return 0;

    const uint32_t database =
        syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_DM_OPEN_DATABASE_BY_TYPE_CREATOR, true, [=]() {
            pacePush16(1);  // dmModeReadOnly
            pacePush32(databaseCreator);
            pacePush32(databaseType);
        });
    if (!database) return 0;

    const uint16_t resourceIndex =
        syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_DM_FIND_RESOURCE, false, [=]() {
            pacePush32(0);
            pacePush16(resourceId);
            pacePush32(resourceType);
            pacePush32(database);
        });
    const uint32_t resource =
        resourceIndex == 0xffff
            ? 0
            : syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_DM_GET_RESOURCE_INDEX, true, [=]() {
                  pacePush16(resourceIndex);
                  pacePush32(database);
              });
    const uint32_t pointer =
        resource ? syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_MEM_HANDLE_LOCK, true,
                              [=]() { pacePush32(resource); })
                 : 0;

    if (resource) {
        if (pointer)
            syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_MEM_HANDLE_UNLOCK, false,
                       [=]() { pacePush32(resource); });
        syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_DM_RELEASE_RESOURCE, false,
                   [=]() { pacePush32(resource); });
    }
    syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_DM_CLOSE_DATABASE, false,
               [=]() { pacePush32(database); });

    // The caller uses this only as a short-lived address for inspecting a code
    // resource that Palm OS has already loaded.
    return pointer;
}

bool syscall68k_NetLibEnsure(struct SyscallDispatch* sd, uint16_t* refNum) {
    if (!refNum || !syscallDispatchPrepare(sd)) return false;

    // One prepare, many injections: try SysLibFind first, then SysLibLoad.
    const char* name = "Net.lib";
    const size_t nameLen = strlen(name) + 1;
    const uint32_t scratch = syscall68k_MemPtrNew(sd, SC_EXECUTE_PURE, nameLen + 2);
    if (!scratch) return false;

    const uint32_t refP = scratch + nameLen;
    const uint8_t initial[2] = {0xff, 0xff};
    bool ok = syscallDispatch_memcpy_fromHost(sd, scratch, name, nameLen) &&
              syscallDispatch_memcpy_fromHost(sd, refP, initial, sizeof(initial));

    uint16_t err = 0xffff;
    if (ok) {
        err = static_cast<uint16_t>(
            syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_SYS_LIB_FIND, false, [=]() {
                pacePush32(refP);
                pacePush32(scratch);
            }));
        uint8_t bytes[2] = {0xff, 0xff};
        syscallDispatch_memcpy_toHost(sd, bytes, refP, sizeof(bytes));
        const uint16_t found = static_cast<uint16_t>((bytes[0] << 8) | bytes[1]);
        if (err == 0 && found != 0xffff) {
            *refNum = found;
            syscall68k_MemPtrFree(sd, SC_EXECUTE_PURE, scratch);
            return true;
        }

        err = static_cast<uint16_t>(
            syscall68k(sd, SC_EXECUTE_FULL, SYSCALL_68K_SYS_LIB_LOAD, false, [=]() {
                pacePush32(refP);
                pacePush32(0x6e65746c /* 'netlc' */);
                pacePush32(0x6c696272 /* 'libr' */);
            }));
        uint8_t loaded[2] = {0xff, 0xff};
        ok = syscallDispatch_memcpy_toHost(sd, loaded, refP, sizeof(loaded));
        const uint16_t loadedRef = static_cast<uint16_t>((loaded[0] << 8) | loaded[1]);
        if (ok && err == 0 && loadedRef != 0xffff) {
            *refNum = loadedRef;
            syscall68k_MemPtrFree(sd, SC_EXECUTE_PURE, scratch);
            return true;
        }
    }

    syscall68k_MemPtrFree(sd, SC_EXECUTE_PURE, scratch);
    return false;
}
