#include "netlib_native.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

#include "CPEndian.h"

#include "CPU.h"
#include "netlib.h"
#include "netlib_backend.h"

namespace {

constexpr uint32_t kHeaderVersionOffset = 0x0c;
constexpr uint32_t kHeaderEntryCountOffset = 0x10;
constexpr uint32_t kBranchTableOffset = 0x24;
constexpr uint32_t kExpectedVersion = 3;

constexpr uint16_t kLevelSocket = 0xffff;
constexpr uint16_t kSocketError = 0x1007;

enum class Entry {
    close,
    getHostByName,
    open,
    openCount,
    openConfig,
    receive,
    select,
    send,
    socketClose,
    connect,
    socketBind,
    socketOpen,
    optionGet,
    optionSet,
    count,
};

struct EntryDefinition {
    Entry entry;
    uint32_t interfaceIndex;
};

constexpr std::array<EntryDefinition, static_cast<size_t>(Entry::count)> kEntryDefinitions{{
    {Entry::close, 9},
    {Entry::getHostByName, 23},
    {Entry::open, 38},
    {Entry::openCount, 40},
    {Entry::openConfig, 41},
    {Entry::receive, 45},
    {Entry::select, 49},
    {Entry::send, 50},
    {Entry::socketClose, 58},
    {Entry::connect, 59},
    {Entry::socketBind, 60},
    {Entry::socketOpen, 61},
    {Entry::optionGet, 62},
    {Entry::optionSet, 63},
}};

std::array<uint32_t, static_cast<size_t>(Entry::count)> entryAddresses;
bool tracing;
uint16_t openCount;

template <typename T>
bool Read(struct ArmCpu* cpu, uint32_t address, T& value) {
    return cpuMemOpExternal(cpu, &value, address, sizeof(value), false);
}

template <typename T>
bool Write(struct ArmCpu* cpu, uint32_t address, const T& value) {
    return cpuMemOpExternal(cpu, const_cast<T*>(&value), address, sizeof(value), true);
}

bool WriteBytes(struct ArmCpu* cpu, uint32_t address, const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        if (!Write(cpu, address + i, bytes[i])) return false;
    }

    return true;
}

std::string ReadString(struct ArmCpu* cpu, uint32_t address) {
    std::string value;
    for (size_t i = 0; address && i < 255; ++i) {
        uint8_t byte;
        if (!Read(cpu, address + i, byte) || byte == 0) break;
        value.push_back(static_cast<char>(byte));
    }

    return value;
}

uint32_t StackArgument(struct ArmCpu* cpu, uint32_t index) {
    uint32_t value = 0;
    Read(cpu, cpuGetRegExternal(cpu, 13) + index * sizeof(value), value);
    return value;
}

void Return(struct ArmCpu* cpu, uint32_t value) {
    cpuSetReg(cpu, 0, value);
    cpuSetReg(cpu, 15, cpuGetRegExternal(cpu, 14));
}

void Done(struct ArmCpu* cpu, uint32_t errorP, int32_t result, uint16_t error = 0) {
    if (errorP) Write(cpu, errorP, error);
    Return(cpu, static_cast<uint32_t>(result));
}

uint32_t DecodeBranchTarget(uint32_t instructionAddress, uint32_t instruction) {
    int32_t displacement = static_cast<int32_t>((instruction & 0x00ffffff) << 8) >> 6;
    return instructionAddress + 8 + displacement;
}

bool DiscoverEntries(struct ArmCpu* cpu, uint32_t codeBase) {
    uint32_t firstInstruction = 0, version = 0, entryCount = 0;
    if (!codeBase || !Read(cpu, codeBase, firstInstruction) ||
        !Read(cpu, codeBase + kHeaderVersionOffset, version) ||
        !Read(cpu, codeBase + kHeaderEntryCountOffset, entryCount) ||
        (firstInstruction & 0xff000000) != 0xea000000 || version != kExpectedVersion)
        return false;

    uint32_t minimum = UINT32_MAX, maximum = 0;
    for (const auto& definition : kEntryDefinitions) {
        if (definition.interfaceIndex >= entryCount) return false;

        const uint32_t instructionAddress =
            codeBase + kBranchTableOffset + definition.interfaceIndex * 4;
        uint32_t instruction = 0;
        if (!Read(cpu, instructionAddress, instruction) ||
            (instruction & 0xff000000) != 0xea000000)
            return false;

        const uint32_t target = DecodeBranchTarget(instructionAddress, instruction);
        entryAddresses[static_cast<size_t>(definition.entry)] = target;
        minimum = std::min(minimum, target);
        maximum = std::max(maximum, target);
    }

    netlibNativeMinAddress = minimum;
    netlibNativeMaxAddress = maximum;
    if (tracing)
        std::fprintf(stderr, "NativeNetLib discovered at %#x (%u entries)\n", codeBase,
                     entryCount);
    return true;
}

bool SocketOpen(struct ArmCpu* cpu) {
    uint16_t error = 0;
    const int16_t handle =
        netlib::SocketOpen(static_cast<int>(cpuGetRegExternal(cpu, 1)),
                           static_cast<int>(cpuGetRegExternal(cpu, 2)),
                           static_cast<int>(cpuGetRegExternal(cpu, 3)), error);
    if (tracing && handle > 0)
        std::fprintf(stderr, "NativeNetLib socket-open handle=%d\n", handle);
    Done(cpu, StackArgument(cpu, 1), handle, error);
    return true;
}

bool SocketBind(struct ArmCpu* cpu) {
    const int16_t handle = static_cast<int16_t>(cpuGetRegExternal(cpu, 1));
    const uint32_t addressP = cpuGetRegExternal(cpu, 2);
    uint16_t family = 0, port = 0, error = 0;
    uint32_t address = 0;
    if (addressP) {
        Read(cpu, addressP, family);
        Read(cpu, addressP + 2, port);
        Read(cpu, addressP + 4, address);
    }

    const int16_t result =
        addressP ? netlib::Bind(handle, family, port, address, error) : -1;
    if (!addressP) error = netlib::kErrorParam;
    Done(cpu, StackArgument(cpu, 1), result, error);
    return true;
}

bool SocketClose(struct ArmCpu* cpu) {
    uint16_t error = 0;
    const int16_t result =
        netlib::SocketClose(static_cast<int16_t>(cpuGetRegExternal(cpu, 1)), error);
    Done(cpu, cpuGetRegExternal(cpu, 3), result, error);
    return true;
}

bool Connect(struct ArmCpu* cpu) {
    const int16_t handle = static_cast<int16_t>(cpuGetRegExternal(cpu, 1));
    const uint32_t addressP = cpuGetRegExternal(cpu, 2);
    uint16_t family = 0, port = 0, error = 0;
    uint32_t address = 0;
    if (addressP) {
        Read(cpu, addressP, family);
        Read(cpu, addressP + 2, port);
        Read(cpu, addressP + 4, address);
    }

    const int16_t result =
        addressP ? netlib::Connect(handle, family, port, address, error) : -1;
    if (!addressP) error = netlib::kErrorParam;
    Done(cpu, StackArgument(cpu, 1), result, error);
    return true;
}

bool Select(struct ArmCpu* cpu) {
    const uint32_t readP = cpuGetRegExternal(cpu, 2);
    const uint32_t writeP = cpuGetRegExternal(cpu, 3);
    const uint32_t exceptP = StackArgument(cpu, 0);
    uint32_t reads = 0, writes = 0, excepts = 0;
    uint16_t error = 0;
    if (readP) Read(cpu, readP, reads);
    if (writeP) Read(cpu, writeP, writes);
    if (exceptP) Read(cpu, exceptP, excepts);

    const int16_t result =
        netlib::Select(reads, writes, excepts, readP, writeP, exceptP,
                       static_cast<int32_t>(StackArgument(cpu, 1)), error);
    if (readP) Write(cpu, readP, reads);
    if (writeP) Write(cpu, writeP, writes);
    if (exceptP) Write(cpu, exceptP, excepts);
    Done(cpu, StackArgument(cpu, 2), result, error);
    return true;
}

bool Send(struct ArmCpu* cpu) {
    const int16_t handle = static_cast<int16_t>(cpuGetRegExternal(cpu, 1));
    const uint32_t bufferP = cpuGetRegExternal(cpu, 2);
    const uint16_t length = static_cast<uint16_t>(cpuGetRegExternal(cpu, 3));
    const uint32_t toAddrP = StackArgument(cpu, 1);
    const uint16_t toLen = static_cast<uint16_t>(StackArgument(cpu, 2));
    std::vector<uint8_t> buffer(length);
    for (uint16_t i = 0; bufferP && i < length; ++i) Read(cpu, bufferP + i, buffer[i]);

    uint16_t family = 0, port = 0;
    uint32_t address = 0;
    if (toAddrP && toLen >= 8) {
        Read(cpu, toAddrP, family);
        Read(cpu, toAddrP + 2, port);
        Read(cpu, toAddrP + 4, address);
    }

    uint16_t error = 0;
    const int16_t result =
        netlib::Send(handle, bufferP ? buffer.data() : nullptr, length,
                     static_cast<uint16_t>(StackArgument(cpu, 0)),
                     static_cast<int32_t>(StackArgument(cpu, 3)), family, port, address,
                     error);
    Done(cpu, StackArgument(cpu, 4), result, error);
    return true;
}

bool Receive(struct ArmCpu* cpu) {
    const int16_t handle = static_cast<int16_t>(cpuGetRegExternal(cpu, 1));
    const uint32_t bufferP = cpuGetRegExternal(cpu, 2);
    const uint16_t length = static_cast<uint16_t>(cpuGetRegExternal(cpu, 3));
    const uint32_t fromAddrP = StackArgument(cpu, 1);
    const uint32_t fromLenP = StackArgument(cpu, 2);
    std::vector<uint8_t> buffer(length);
    uint16_t error = 0, outFamily = 0, outPort = 0;
    uint32_t outAddress = 0;
    const int16_t result =
        netlib::Receive(handle, bufferP ? buffer.data() : nullptr, length,
                        static_cast<uint16_t>(StackArgument(cpu, 0)),
                        static_cast<int32_t>(StackArgument(cpu, 3)), fromAddrP ? 2 : 0,
                        outFamily, outPort, outAddress, error);
    if (result > 0) {
        WriteBytes(cpu, bufferP, buffer.data(), result);
        if (fromAddrP) {
            Write(cpu, fromAddrP, outFamily);
            Write(cpu, fromAddrP + 2, outPort);
            Write(cpu, fromAddrP + 4, outAddress);
        }
        if (fromLenP) {
            const uint16_t addressLength = 8;
            Write(cpu, fromLenP, addressLength);
        }
    }
    Done(cpu, StackArgument(cpu, 4), result, error);
    return true;
}

bool OptionGet(struct ArmCpu* cpu) {
    const int16_t handle = static_cast<int16_t>(cpuGetRegExternal(cpu, 1));
    const uint16_t level = static_cast<uint16_t>(cpuGetRegExternal(cpu, 2));
    const uint16_t option = static_cast<uint16_t>(cpuGetRegExternal(cpu, 3));
    const uint32_t valueP = StackArgument(cpu, 0);
    const uint32_t lengthP = StackArgument(cpu, 1);
    const uint32_t errorP = StackArgument(cpu, 3);

    if (!valueP || !lengthP || level != kLevelSocket || option != kSocketError) {
        Done(cpu, errorP, -1, netlib::kErrorParam);
        return true;
    }

    uint16_t value = 0, error = 0;
    const int16_t result = netlib::OptionGetError(handle, value, error);
    if (result == 0) {
        Write(cpu, valueP, value);
        Write(cpu, lengthP, static_cast<uint16_t>(2));
    }

    Done(cpu, errorP, result, error);
    return true;
}

bool OptionSet(struct ArmCpu* cpu) {
    const int16_t handle = static_cast<int16_t>(cpuGetRegExternal(cpu, 1));
    const uint16_t level = static_cast<uint16_t>(cpuGetRegExternal(cpu, 2));
    const uint16_t option = static_cast<uint16_t>(cpuGetRegExternal(cpu, 3));
    const uint32_t valueP = StackArgument(cpu, 0);
    const uint16_t length = static_cast<uint16_t>(StackArgument(cpu, 1));
    uint16_t value = 0, lingerSeconds = 0, error = 0;
    if (valueP) {
        if (length == 1) {
            uint8_t byte = 0;
            Read(cpu, valueP, byte);
            value = byte;
        } else {
            Read(cpu, valueP, value);
        }
        if (length == 4) Read(cpu, valueP + 2, lingerSeconds);
    }

    const int16_t result = valueP ? netlib::OptionSet(handle, level, option, value != 0, length,
                                                      lingerSeconds, error)
                                  : -1;
    if (!valueP) error = netlib::kErrorParam;
    Done(cpu, StackArgument(cpu, 3), result, error);
    return true;
}

bool GetHostByName(struct ArmCpu* cpu) {
    const uint32_t nameP = cpuGetRegExternal(cpu, 1);
    const uint32_t bufferP = cpuGetRegExternal(cpu, 2);
    const uint32_t errorP = StackArgument(cpu, 0);
    const std::string name = ReadString(cpu, nameP);
    if (name.empty() || !bufferP) {
        Done(cpu, errorP, 0, netlib::kErrorParam);
        return true;
    }

    uint32_t address = 0;
    uint16_t error = 0;
    if (!netlib::GetHostByName(name, address, error)) {
        Done(cpu, errorP, 0, error);
        return true;
    }

    const uint32_t canonicalNameP = bufferP + 16;
    const uint32_t aliasesP = bufferP + 272;
    const uint32_t addressesP = bufferP + 536;
    const uint32_t addressP = bufferP + 552;
    const uint32_t zero32 = 0;
    const uint16_t family = 2, addressLength = 4;
    Write(cpu, bufferP, canonicalNameP);
    Write(cpu, bufferP + 4, aliasesP);
    Write(cpu, bufferP + 8, family);
    Write(cpu, bufferP + 10, addressLength);
    Write(cpu, bufferP + 12, addressesP);
    WriteBytes(cpu, canonicalNameP, name.c_str(), std::min<size_t>(name.size() + 1, 256));
    Write(cpu, aliasesP, zero32);
    Write(cpu, addressesP, addressP);
    Write(cpu, addressesP + 4, zero32);
    Write(cpu, addressP, be32toh(address));

    if (tracing) std::fprintf(stderr, "NativeNetLib get-host-by-name %s\n", name.c_str());
    Done(cpu, errorP, bufferP);
    return true;
}

Entry FindEntry(uint32_t address) {
    for (size_t i = 0; i < entryAddresses.size(); ++i) {
        if (entryAddresses[i] == address) return static_cast<Entry>(i);
    }

    return Entry::count;
}

}  // namespace

extern "C" {
uint32_t netlibNativeMinAddress = 1;
uint32_t netlibNativeMaxAddress = 0;
}

bool netlibNativeConfigure(bool enabled, bool trace, struct ArmCpu* cpu, uint32_t codeBase) {
    netlibNativeReset();
    tracing = trace;
    return !enabled || DiscoverEntries(cpu, codeBase);
}

void netlibNativeReset(void) {
    entryAddresses.fill(0);
    openCount = 0;
    netlibNativeMinAddress = 1;
    netlibNativeMaxAddress = 0;
}

uint32_t netlibNativeEntryForTrap(uint16_t trap) {
    Entry entry;
    switch (trap) {
        case 0xa801: entry = Entry::open; break;
        case 0xa802: entry = Entry::close; break;
        case 0xa807: entry = Entry::socketOpen; break;
        case 0xa808: entry = Entry::socketClose; break;
        case 0xa80a: entry = Entry::optionGet; break;
        case 0xa80b: entry = Entry::socketBind; break;
        case 0xa80c: entry = Entry::connect; break;
        case 0xa811: entry = Entry::send; break;
        case 0xa813: entry = Entry::receive; break;
        case 0xa815: entry = Entry::select; break;
        case 0xa81b: entry = Entry::getHostByName; break;
        default: return 0;
    }

    return entryAddresses[static_cast<size_t>(entry)];
}

bool netlibNativeHandle(struct ArmCpu* cpu, uint32_t address) {
    const Entry entry = FindEntry(address);
    switch (entry) {
        case Entry::open:
        case Entry::openConfig: {
            const uint32_t errorP = entry == Entry::open ? cpuGetRegExternal(cpu, 1)
                                                        : cpuGetRegExternal(cpu, 3);
            const uint16_t noError = 0;
            if (errorP) Write(cpu, errorP, noError);
            ++openCount;
            Return(cpu, 0);
            return true;
        }

        case Entry::close:
            if (openCount) --openCount;
            Return(cpu, 0);
            return true;

        case Entry::openCount: {
            const uint32_t countP = cpuGetRegExternal(cpu, 1);
            if (countP) Write(cpu, countP, openCount);
            Return(cpu, 0);
            return true;
        }

        case Entry::getHostByName:
            return GetHostByName(cpu);
        case Entry::socketOpen:
            return SocketOpen(cpu);
        case Entry::socketBind:
            return SocketBind(cpu);
        case Entry::socketClose:
            return SocketClose(cpu);
        case Entry::connect:
            return Connect(cpu);
        case Entry::select:
            return Select(cpu);
        case Entry::send:
            return Send(cpu);
        case Entry::receive:
            return Receive(cpu);
        case Entry::optionGet:
            return OptionGet(cpu);
        case Entry::optionSet:
            return OptionSet(cpu);
        case Entry::count:
            return false;
    }
}
