#include "netlib.h"

#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <string>
#include <vector>

#include "netlib_backend.h"
#include "netlib_native.h"
#include "pace.h"

namespace {

constexpr uint16_t kOpen = 0xa801;
constexpr uint16_t kClose = 0xa802;
constexpr uint16_t kSocketOpen = 0xa807;
constexpr uint16_t kSocketClose = 0xa808;
constexpr uint16_t kOptionSet = 0xa809;
constexpr uint16_t kOptionGet = 0xa80a;
constexpr uint16_t kConnect = 0xa80c;
constexpr uint16_t kSend = 0xa811;
constexpr uint16_t kReceive = 0xa813;
constexpr uint16_t kSelect = 0xa815;
constexpr uint16_t kGetHostByName = 0xa81b;
constexpr uint16_t kLevelSocket = 0xffff;
constexpr uint16_t kSocketError = 0x1007;

bool enabled, tracing;
uint16_t refNum = 7, openCount;

uint32_t StackPointer() { return paceGetAreg(7); }
uint16_t Argument16(uint32_t offset) { return paceGet16(StackPointer() + offset); }
uint32_t Argument32(uint32_t offset) { return paceGet32(StackPointer() + offset); }

void SetResult(int16_t value) {
    paceSetDreg(0, static_cast<uint32_t>(static_cast<int32_t>(value)));
}

void SetError(uint32_t address, uint16_t value) {
    if (address) paceSet16(address, value);
}

bool Done(uint32_t errorP, int16_t result, uint16_t error = 0) {
    SetError(errorP, error);
    SetResult(result);
    return true;
}

void ReadBytes(uint32_t source, void* destination, size_t length) {
    auto* bytes = static_cast<uint8_t*>(destination);
    for (size_t i = 0; i < length; ++i) bytes[i] = paceGet8(source + i);
}

void WriteBytes(uint32_t destination, const void* source, size_t length) {
    const auto* bytes = static_cast<const uint8_t*>(source);
    for (size_t i = 0; i < length; ++i) paceSet8(destination + i, bytes[i]);
}

std::string ReadString(uint32_t address) {
    std::string value;
    for (size_t i = 0; address && i < 255; ++i) {
        const char character = static_cast<char>(paceGet8(address + i));
        if (!character) break;
        value.push_back(character);
    }

    return value;
}

void Trace(uint16_t trap, const char* name) {
    if (tracing) std::fprintf(stderr, "NetLib[%u] %s (%#06x)\n", refNum, name, trap);
}

bool SocketOpen(uint16_t trap) {
    Trace(trap, "socket-open");
    const int domain = paceGet8(StackPointer() + 2);
    const int type = paceGet8(StackPointer() + 4);
    const int protocol = static_cast<int16_t>(Argument16(6));
    const uint32_t errorP = Argument32(12);
    if (tracing)
        std::fprintf(stderr, "NetLib[%u] socket-open args domain=%d type=%d protocol=%d\n",
                     refNum, domain, type, protocol);
    uint16_t error = 0;
    const int16_t handle = netlib::SocketOpen(domain, type, protocol, error);
    if (tracing)
        std::fprintf(stderr, "NetLib[%u] socket-open result handle=%d error=%u\n", refNum,
                     handle, error);
    return Done(errorP, handle, error);
}

bool SocketClose(uint16_t trap) {
    Trace(trap, "socket-close");
    const uint32_t errorP = Argument32(8);
    uint16_t error = 0;
    const int16_t result =
        netlib::SocketClose(static_cast<int16_t>(Argument16(2)), error);
    return Done(errorP, result, error);
}

bool OptionSet(uint16_t trap) {
    Trace(trap, "option-set");
    const int16_t handle = static_cast<int16_t>(Argument16(2));
    const uint16_t level = Argument16(4);
    const uint16_t option = Argument16(6);
    const uint32_t valueP = Argument32(8);
    const uint16_t length = Argument16(12);
    const uint32_t errorP = Argument32(18);
    if (!valueP) return Done(errorP, -1, netlib::kErrorParam);

    const bool value = length == 1 ? paceGet8(valueP) != 0 : paceGet16(valueP) != 0;
    const uint16_t lingerSeconds = length == 4 ? paceGet16(valueP + 2) : 0;
    uint16_t error = 0;
    const int16_t result =
        netlib::OptionSet(handle, level, option, value, length, lingerSeconds, error);
    return Done(errorP, result, error);
}

bool OptionGet(uint16_t trap) {
    Trace(trap, "option-get");
    const int16_t handle = static_cast<int16_t>(Argument16(2));
    const uint16_t level = Argument16(4);
    const uint16_t option = Argument16(6);
    const uint32_t valueP = Argument32(8);
    const uint32_t lengthP = Argument32(12);
    const uint32_t errorP = Argument32(20);
    if (!valueP || !lengthP || level != kLevelSocket || option != kSocketError)
        return Done(errorP, -1, netlib::kErrorParam);

    uint16_t value = 0, error = 0;
    const int16_t result = netlib::OptionGetError(handle, value, error);
    if (result == 0) {
        paceSet16(valueP, value);
        paceSet16(lengthP, 2);
    }
    return Done(errorP, result, error);
}

bool Connect(uint16_t trap) {
    Trace(trap, "connect");
    const int16_t handle = static_cast<int16_t>(Argument16(2));
    const uint32_t addressP = Argument32(4);
    const uint32_t errorP = Argument32(14);
    if (!addressP) return Done(errorP, -1, netlib::kErrorParam);

    const uint16_t family = paceGet16(addressP);
    const uint16_t port = htons(paceGet16(addressP + 2));
    const uint32_t address = htonl(paceGet32(addressP + 4));
    uint16_t error = 0;
    const int16_t result = netlib::Connect(handle, family, port, address, error);
    return Done(errorP, result, error);
}

bool Send(uint16_t trap) {
    Trace(trap, "send");
    const int16_t handle = static_cast<int16_t>(Argument16(2));
    const uint32_t bufferP = Argument32(4);
    const uint16_t length = Argument16(8);
    const uint32_t toAddrP = Argument32(12);
    const uint16_t toLen = Argument16(16);
    const uint32_t errorP = Argument32(22);
    std::vector<uint8_t> buffer(length);
    if (bufferP) ReadBytes(bufferP, buffer.data(), length);

    uint16_t family = 0, port = 0;
    uint32_t address = 0;
    if (toAddrP && toLen >= 8) {
        family = paceGet16(toAddrP);
        port = htons(paceGet16(toAddrP + 2));
        address = htonl(paceGet32(toAddrP + 4));
    }

    uint16_t error = 0;
    const int16_t result =
        netlib::Send(handle, bufferP ? buffer.data() : nullptr, length, Argument16(10),
                     static_cast<int32_t>(Argument32(18)), family, port, address, error);
    return Done(errorP, result, error);
}

bool Receive(uint16_t trap) {
    Trace(trap, "receive");
    const int16_t handle = static_cast<int16_t>(Argument16(2));
    const uint32_t bufferP = Argument32(4);
    const uint16_t length = Argument16(8);
    const uint32_t fromAddrP = Argument32(12);
    const uint32_t fromLenP = Argument32(16);
    const uint32_t errorP = Argument32(24);
    std::vector<uint8_t> buffer(length);
    uint16_t outFamily = 0, outPort = 0;
    uint32_t outAddress = 0;
    uint16_t error = 0;
    const int16_t result =
        netlib::Receive(handle, bufferP ? buffer.data() : nullptr, length, Argument16(10),
                        static_cast<int32_t>(Argument32(20)), fromAddrP ? 2 : 0, outFamily,
                        outPort, outAddress, error);
    if (result > 0) {
        WriteBytes(bufferP, buffer.data(), result);
        if (fromAddrP) {
            paceSet16(fromAddrP, outFamily);
            paceSet16(fromAddrP + 2, ntohs(outPort));
            paceSet32(fromAddrP + 4, ntohl(outAddress));
        }
        if (fromLenP) paceSet16(fromLenP, 8);
    }
    return Done(errorP, result, error);
}

bool Select(uint16_t trap) {
    Trace(trap, "select");
    const uint32_t readP = Argument32(4);
    const uint32_t writeP = Argument32(8);
    const uint32_t exceptP = Argument32(12);
    const uint32_t errorP = Argument32(20);
    uint32_t reads = readP ? paceGet32(readP) : 0;
    uint32_t writes = writeP ? paceGet32(writeP) : 0;
    uint32_t excepts = exceptP ? paceGet32(exceptP) : 0;
    uint16_t error = 0;
    const int16_t result =
        netlib::Select(reads, writes, excepts, readP, writeP, exceptP,
                       static_cast<int32_t>(Argument32(16)), error);
    if (readP) paceSet32(readP, reads);
    if (writeP) paceSet32(writeP, writes);
    if (exceptP) paceSet32(exceptP, excepts);
    return Done(errorP, result, error);
}

bool GetHostByName(uint16_t trap) {
    Trace(trap, "get-host-by-name");
    const std::string name = ReadString(Argument32(2));
    const uint32_t bufferP = Argument32(6);
    const uint32_t errorP = Argument32(14);
    if (name.empty() || !bufferP) {
        SetError(errorP, netlib::kErrorParam);
        paceSetAreg(0, 0);
        return true;
    }

    uint32_t address = 0;
    uint16_t error = 0;
    if (!netlib::GetHostByName(name, address, error)) {
        SetError(errorP, error);
        paceSetAreg(0, 0);
        return true;
    }

    const uint32_t canonicalNameP = bufferP + 16;
    const uint32_t aliasesP = bufferP + 272;
    const uint32_t addressesP = bufferP + 536;
    const uint32_t addressP = bufferP + 552;
    paceSet32(bufferP, canonicalNameP);
    paceSet32(bufferP + 4, aliasesP);
    paceSet16(bufferP + 8, 2);
    paceSet16(bufferP + 10, 4);
    paceSet32(bufferP + 12, addressesP);
    WriteBytes(canonicalNameP, name.c_str(), std::min<size_t>(name.size() + 1, 256));
    paceSet32(aliasesP, 0);
    paceSet32(addressesP, addressP);
    paceSet32(addressesP + 4, 0);
    paceSet32(addressP, ntohl(address));
    SetError(errorP, 0);
    paceSetAreg(0, bufferP);
    return true;
}

}  // namespace

extern "C" bool netlibConfigure(bool enable, bool trace, uint16_t reference,
                                 struct ArmCpu* cpu, uint32_t nativeCodeBase) {
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
    (void)enable;
    (void)trace;
    (void)reference;
    (void)cpu;
    (void)nativeCodeBase;

    return false;
#else
    netlibReset();
    std::signal(SIGPIPE, SIG_IGN);
    enabled = enable;
    tracing = trace;
    refNum = reference;
    return netlibNativeConfigure(enable, trace, cpu, nativeCodeBase);
#endif
}

extern "C" void netlibReset(void) {
    netlib::Reset();
    netlibNativeReset();
    openCount = 0;
}

extern "C" bool netlibHandle(uint16_t trap) {
    if (!enabled || Argument16(0) != refNum) return false;

    switch (trap) {
        case kOpen:
            Trace(trap, "open");
            ++openCount;
            SetError(Argument32(2), 0);
            SetResult(0);
            return true;
        case kClose:
            Trace(trap, "close");
            if (openCount) --openCount;
            SetResult(0);
            return true;
        case kSocketOpen:
            return SocketOpen(trap);
        case kSocketClose:
            return SocketClose(trap);
        case kOptionSet:
            return OptionSet(trap);
        case kOptionGet:
            return OptionGet(trap);
        case kConnect:
            return Connect(trap);
        case kSend:
            return Send(trap);
        case kReceive:
            return Receive(trap);
        case kSelect:
            return Select(trap);
        case kGetHostByName:
            return GetHostByName(trap);
        default:
            Trace(trap, "unsupported");
            return false;
    }
}

extern "C" bool netlibHandleNative(struct ArmCpu* cpu, uint32_t address) {
    return enabled && netlibNativeHandle(cpu, address);
}

extern "C" uint16_t netlibGetRefNum(void) { return refNum; }
