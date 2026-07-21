#include "netlib.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "pace.h"

namespace {
constexpr uint16_t kOpen = 0xa801, kClose = 0xa802;
constexpr uint16_t kSocketOpen = 0xa807, kSocketClose = 0xa808;
constexpr uint16_t kOptionSet = 0xa809, kOptionGet = 0xa80a;
constexpr uint16_t kConnect = 0xa80c, kSend = 0xa811, kReceive = 0xa813;
constexpr uint16_t kSelect = 0xa815, kGetHostByName = 0xa81b;
constexpr uint16_t kNetError = 0x1200;
constexpr uint16_t kParam = kNetError | 4, kNoSockets = kNetError | 5;
constexpr uint16_t kSocketNotOpen = kNetError | 8, kNotConnected = kNetError | 11;
constexpr uint16_t kInternal = kNetError | 17, kTimeout = kNetError | 18;
constexpr uint16_t kAlreadyConnected = kNetError | 19, kClosed = kNetError | 20;
constexpr uint16_t kWrongType = kNetError | 22, kNoSocket = kNetError | 33;
constexpr uint16_t kUnknownProtocol = kNetError | 43, kWouldBlock = kNetError | 47;
constexpr uint16_t kAlreadyPending = kNetError | 48, kDnsUnreachable = kNetError | 59;
constexpr uint16_t kDnsFailure = kNetError | 61, kDnsNoName = kNetError | 62;
constexpr uint16_t kDnsRefused = kNetError | 64, kNoRoute = kNetError | 75;
constexpr uint16_t kLevelTcp = 6, kLevelSocket = 0xffff;
constexpr uint16_t kTcpNoDelay = 1, kSocketLinger = 0x0080;
constexpr uint16_t kSocketError = 0x1007, kNonBlocking = 0x2000;

struct Slot {
    int fd{-1};
    bool nonBlocking{false};
};

bool enabled, tracing;
uint16_t refNum = 7, openCount;
std::array<Slot, 32> slots;

uint32_t sp() { return paceGetAreg(7); }
uint16_t a16(uint32_t n) { return paceGet16(sp() + n); }
uint32_t a32(uint32_t n) { return paceGet32(sp() + n); }
void result16(int16_t value) { paceSetDreg(0, static_cast<uint32_t>(static_cast<int32_t>(value))); }
void error(uint32_t address, uint16_t value) {
    if (address) paceSet16(address, value);
}
void done(uint32_t errP, int16_t result, uint16_t err = 0) {
    error(errP, err);
    result16(result);
}
void fromPalm(uint32_t src, void* dest, size_t len) {
    auto* p = static_cast<uint8_t*>(dest);
    for (size_t i = 0; i < len; ++i) p[i] = paceGet8(src + i);
}
void toPalm(uint32_t dest, const void* src, size_t len) {
    const auto* p = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) paceSet8(dest + i, p[i]);
}
std::string palmString(uint32_t address) {
    std::string value;
    for (size_t i = 0; address && i < 255; ++i) {
        char c = static_cast<char>(paceGet8(address + i));
        if (!c) break;
        value.push_back(c);
    }
    return value;
}
void log(uint16_t trap, const char* name) {
    if (tracing) std::fprintf(stderr, "NetLib[%u] %s (%#06x)\n", refNum, name, trap);
}
uint16_t palmErrno(int err) {
    if (err == EWOULDBLOCK || err == EAGAIN || err == EINPROGRESS) return kWouldBlock;
    switch (err) {
        case EALREADY: return kAlreadyPending;
        case ENOTSOCK: return kNoSocket;
        case ENOPROTOOPT: case EPROTONOSUPPORT: return kUnknownProtocol;
        case ESOCKTNOSUPPORT: case EOPNOTSUPP: return kWrongType;
        case EISCONN: return kAlreadyConnected;
        case ENOTCONN: return kNotConnected;
        case ETIMEDOUT: case ECONNREFUSED: return kTimeout;
        case ECONNABORTED: case ECONNRESET: case EPIPE: return kClosed;
        case EHOSTUNREACH: case ENETUNREACH: return kNoRoute;
        default: return kInternal;
    }
}
uint16_t palmGai(int err) {
    switch (err) {
        case EAI_NONAME: return kDnsNoName;
        case EAI_AGAIN: return kDnsFailure;
        case EAI_FAIL: return kDnsRefused;
        default: return kDnsUnreachable;
    }
}
Slot* getSlot(int16_t handle) {
    return handle > 0 && static_cast<size_t>(handle) < slots.size() && slots[handle].fd >= 0
               ? &slots[handle]
               : nullptr;
}
int16_t addSlot(int fd) {
    for (size_t i = 1; i < slots.size(); ++i)
        if (slots[i].fd < 0) {
            slots[i].fd = fd;
            return static_cast<int16_t>(i);
        }
    return -1;
}
bool addressFromPalm(uint32_t p, sockaddr_in& address) {
    if (!p || paceGet16(p) != 2) return false;
    std::memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(paceGet16(p + 2));
    address.sin_addr.s_addr = htonl(paceGet32(p + 4));
    return true;
}
int msgFlags(uint16_t flags) {
    return ((flags & 1) ? MSG_OOB : 0) | ((flags & 2) ? MSG_PEEK : 0) |
           ((flags & 4) ? MSG_DONTROUTE : 0);
}
int waitFor(Slot* slot, bool writing, int32_t ticks) {
    if (slot->nonBlocking || ticks < 0) return 1;
    fd_set descriptors;
    FD_ZERO(&descriptors);
    FD_SET(slot->fd, &descriptors);
    timeval timeout{ticks / 100, (ticks % 100) * 10000};
    return select(slot->fd + 1, writing ? nullptr : &descriptors,
                  writing ? &descriptors : nullptr, nullptr, &timeout);
}

bool socketOpen(uint16_t trap) {
    log(trap, "socket-open");
    const int domain = paceGet8(sp() + 2), type = paceGet8(sp() + 4);
    const int protocol = static_cast<int16_t>(a16(6));
    const uint32_t errP = a32(12);
    if (tracing) std::fprintf(stderr, "  domain=%d type=%d protocol=%d errP=%#010x\n",
                              domain, type, protocol, errP);
    if (domain != 2 || (type != 1 && type != 2)) return done(errP, -1, kParam), true;
    const int fd = socket(AF_INET, type == 1 ? SOCK_STREAM : SOCK_DGRAM, protocol);
    if (fd < 0) return done(errP, -1, palmErrno(errno)), true;
    const int16_t handle = addSlot(fd);
    if (handle < 0) {
        close(fd);
        return done(errP, -1, kNoSockets), true;
    }
    return done(errP, handle), true;
}
bool socketClose(uint16_t trap) {
    log(trap, "socket-close");
    const int16_t handle = static_cast<int16_t>(a16(2));
    const uint32_t errP = a32(8);
    Slot* slot = getSlot(handle);
    if (!slot) return done(errP, -1, kSocketNotOpen), true;
    close(slot->fd);
    *slot = Slot{};
    return done(errP, 0), true;
}
bool optionSet(uint16_t trap) {
    log(trap, "option-set");
    Slot* slot = getSlot(static_cast<int16_t>(a16(2)));
    const uint16_t level = a16(4), option = a16(6), len = a16(12);
    const uint32_t valueP = a32(8), errP = a32(18);
    if (!slot || !valueP) return done(errP, -1, slot ? kParam : kSocketNotOpen), true;
    const int value = len == 1 ? paceGet8(valueP) != 0 : paceGet16(valueP) != 0;
    if (level == kLevelSocket && option == kNonBlocking) {
        const int flags = fcntl(slot->fd, F_GETFL, 0);
        if (flags >= 0 && fcntl(slot->fd, F_SETFL, value ? flags | O_NONBLOCK : flags & ~O_NONBLOCK) == 0)
            return slot->nonBlocking = value, done(errP, 0), true;
    } else if (level == kLevelTcp && option == kTcpNoDelay &&
               setsockopt(slot->fd, IPPROTO_TCP, TCP_NODELAY, &value, sizeof(value)) == 0) {
        return done(errP, 0), true;
    } else if (level == kLevelSocket && option == kSocketLinger && len == 4) {
        linger setting{static_cast<int16_t>(paceGet16(valueP)),
                       static_cast<int16_t>(paceGet16(valueP + 2))};
        if (setsockopt(slot->fd, SOL_SOCKET, SO_LINGER, &setting, sizeof(setting)) == 0)
            return done(errP, 0), true;
    }
    return done(errP, -1, palmErrno(errno)), true;
}
bool optionGet(uint16_t trap) {
    log(trap, "option-get");
    Slot* slot = getSlot(static_cast<int16_t>(a16(2)));
    const uint16_t level = a16(4), option = a16(6);
    const uint32_t valueP = a32(8), lenP = a32(12), errP = a32(20);
    if (!slot || !valueP || !lenP) return done(errP, -1, slot ? kParam : kSocketNotOpen), true;
    if (level != kLevelSocket || option != kSocketError) return done(errP, -1, kParam), true;
    int value = 0;
    socklen_t len = sizeof(value);
    if (getsockopt(slot->fd, SOL_SOCKET, SO_ERROR, &value, &len) < 0)
        return done(errP, -1, palmErrno(errno)), true;
    paceSet16(valueP, value ? palmErrno(value) : 0);
    paceSet16(lenP, 2);
    return done(errP, 0), true;
}
bool connectSocket(uint16_t trap) {
    log(trap, "connect");
    Slot* slot = getSlot(static_cast<int16_t>(a16(2)));
    const uint32_t errP = a32(14);
    sockaddr_in address;
    if (!slot || !addressFromPalm(a32(4), address))
        return done(errP, -1, slot ? kParam : kSocketNotOpen), true;
    if (connect(slot->fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0)
        return done(errP, 0), true;
    return done(errP, -1, palmErrno(errno)), true;
}
bool sendData(uint16_t trap) {
    log(trap, "send");
    Slot* slot = getSlot(static_cast<int16_t>(a16(2)));
    const uint32_t bufferP = a32(4), errP = a32(22);
    const uint16_t len = a16(8);
    if (!slot || (!bufferP && len)) return done(errP, -1, slot ? kParam : kSocketNotOpen), true;
    std::vector<uint8_t> buffer(len);
    fromPalm(bufferP, buffer.data(), len);
    const int ready = waitFor(slot, true, static_cast<int32_t>(a32(18)));
    if (ready <= 0) return done(errP, -1, ready == 0 ? kTimeout : palmErrno(errno)), true;
    const ssize_t count = send(slot->fd, buffer.data(), len, msgFlags(a16(10)));
    return count < 0 ? (done(errP, -1, palmErrno(errno)), true)
                     : (done(errP, static_cast<int16_t>(count)), true);
}
bool receiveData(uint16_t trap) {
    log(trap, "receive");
    Slot* slot = getSlot(static_cast<int16_t>(a16(2)));
    const uint32_t bufferP = a32(4), errP = a32(24);
    const uint16_t len = a16(8);
    if (!slot || (!bufferP && len)) return done(errP, -1, slot ? kParam : kSocketNotOpen), true;
    std::vector<uint8_t> buffer(len);
    const int ready = waitFor(slot, false, static_cast<int32_t>(a32(20)));
    if (ready <= 0) return done(errP, -1, ready == 0 ? kTimeout : palmErrno(errno)), true;
    const ssize_t count = recv(slot->fd, buffer.data(), len, msgFlags(a16(10)));
    if (count < 0) return done(errP, -1, palmErrno(errno)), true;
    if (count) toPalm(bufferP, buffer.data(), count);
    return done(errP, static_cast<int16_t>(count)), true;
}
bool selectSockets(uint16_t trap) {
    log(trap, "select");
    const uint32_t readP = a32(4), writeP = a32(8), exceptP = a32(12), errP = a32(20);
    fd_set reads, writes, excepts;
    FD_ZERO(&reads); FD_ZERO(&writes); FD_ZERO(&excepts);
    const uint32_t pr = readP ? paceGet32(readP) : 0, pw = writeP ? paceGet32(writeP) : 0;
    const uint32_t pe = exceptP ? paceGet32(exceptP) : 0;
    int maxFd = -1;
    for (size_t h = 1; h < slots.size(); ++h) if (slots[h].fd >= 0) {
        const uint32_t bit = uint32_t{1} << h;
        if (pr & bit) FD_SET(slots[h].fd, &reads);
        if (pw & bit) FD_SET(slots[h].fd, &writes);
        if (pe & bit) FD_SET(slots[h].fd, &excepts);
        if ((pr | pw | pe) & bit) maxFd = std::max(maxFd, slots[h].fd);
    }
    const int32_t ticks = static_cast<int32_t>(a32(16));
    timeval timeout{ticks > 0 ? ticks / 100 : 0, ticks > 0 ? (ticks % 100) * 10000 : 0};
    const int count = select(maxFd + 1, readP ? &reads : nullptr, writeP ? &writes : nullptr,
                             exceptP ? &excepts : nullptr, ticks < 0 ? nullptr : &timeout);
    if (count < 0) return done(errP, -1, palmErrno(errno)), true;
    uint32_t rr = 0, rw = 0, re = 0;
    for (size_t h = 1; h < slots.size(); ++h) if (slots[h].fd >= 0) {
        if (FD_ISSET(slots[h].fd, &reads)) rr |= uint32_t{1} << h;
        if (FD_ISSET(slots[h].fd, &writes)) rw |= uint32_t{1} << h;
        if (FD_ISSET(slots[h].fd, &excepts)) re |= uint32_t{1} << h;
    }
    if (readP) paceSet32(readP, rr);
    if (writeP) paceSet32(writeP, rw);
    if (exceptP) paceSet32(exceptP, re);
    return done(errP, static_cast<int16_t>(count)), true;
}
bool getHost(uint16_t trap) {
    log(trap, "get-host-by-name");
    const std::string name = palmString(a32(2));
    const uint32_t bufferP = a32(6), errP = a32(14);
    if (name.empty() || !bufferP) return error(errP, kParam), paceSetAreg(0, 0), true;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const int status = getaddrinfo(name.c_str(), nullptr, &hints, &result);
    if (status || !result) {
        if (result) freeaddrinfo(result);
        error(errP, palmGai(status));
        paceSetAreg(0, 0);
        return true;
    }
    const uint32_t address = ntohl(reinterpret_cast<sockaddr_in*>(result->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(result);
    const uint32_t nameP = bufferP + 16, aliasesP = bufferP + 272;
    const uint32_t addressesP = bufferP + 536, addressP = bufferP + 552;
    paceSet32(bufferP, nameP); paceSet32(bufferP + 4, aliasesP);
    paceSet16(bufferP + 8, 2); paceSet16(bufferP + 10, 4); paceSet32(bufferP + 12, addressesP);
    toPalm(nameP, name.c_str(), std::min<size_t>(name.size() + 1, 256));
    paceSet32(aliasesP, 0); paceSet32(addressesP, addressP); paceSet32(addressesP + 4, 0);
    paceSet32(addressP, address); error(errP, 0); paceSetAreg(0, bufferP);
    return true;
}
}  // namespace

extern "C" void netlibConfigure(bool enable, bool trace, uint16_t reference) {
    netlibReset();
    std::signal(SIGPIPE, SIG_IGN);
    enabled = enable; tracing = trace; refNum = reference;
}
extern "C" void netlibReset(void) {
    for (auto& slot : slots) { if (slot.fd >= 0) close(slot.fd); slot = Slot{}; }
    openCount = 0;
}
extern "C" bool netlibHandle(uint16_t trap) {
    if (!enabled || a16(0) != refNum) return false;
    switch (trap) {
        case kOpen: log(trap, "open"); ++openCount; error(a32(2), 0); result16(0); return true;
        case kClose: log(trap, "close"); if (openCount) --openCount; result16(0); return true;
        case kSocketOpen: return socketOpen(trap);
        case kSocketClose: return socketClose(trap);
        case kOptionSet: return optionSet(trap);
        case kOptionGet: return optionGet(trap);
        case kConnect: return connectSocket(trap);
        case kSend: return sendData(trap);
        case kReceive: return receiveData(trap);
        case kSelect: return selectSockets(trap);
        case kGetHostByName: return getHost(trap);
        default: return false;
    }
}
