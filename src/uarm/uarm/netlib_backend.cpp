#include "netlib_backend.h"

#if defined(_WIN32) || defined(__EMSCRIPTEN__)

namespace netlib {

void Reset() {}

int16_t SocketOpen(int, int, int, uint16_t& error) {
    error = kErrorInternal;
    return -1;
}

int16_t SocketClose(int16_t, uint16_t& error) {
    error = kErrorInternal;
    return -1;
}

int16_t OptionSet(int16_t, uint16_t, uint16_t, bool, uint16_t, uint16_t, uint16_t& error) {
    error = kErrorInternal;
    return -1;
}

int16_t OptionGetError(int16_t, uint16_t& value, uint16_t& error) {
    value = 0;
    error = kErrorInternal;
    return -1;
}

int16_t Bind(int16_t, uint16_t, uint16_t, uint32_t, uint16_t& error) {
    error = kErrorInternal;
    return -1;
}

int16_t Connect(int16_t, uint16_t, uint16_t, uint32_t, uint16_t& error) {
    error = kErrorInternal;
    return -1;
}

int16_t Send(int16_t, const void*, uint16_t, uint16_t, int32_t, uint16_t, uint16_t, uint32_t,
             uint16_t& error) {
    error = kErrorInternal;
    return -1;
}

int16_t Receive(int16_t, void*, uint16_t, uint16_t, int32_t, uint16_t, uint16_t&, uint16_t&,
                uint32_t&, uint16_t& error) {
    error = kErrorInternal;
    return -1;
}

int16_t Select(uint32_t& reads, uint32_t& writes, uint32_t& excepts, bool, bool, bool, int32_t,
               uint16_t& error) {
    reads = 0;
    writes = 0;
    excepts = 0;
    error = kErrorInternal;
    return -1;
}

bool GetHostByName(const std::string&, uint32_t& address, uint16_t& error) {
    address = 0;
    error = kErrorInternal;
    return false;
}

}  // namespace netlib

#else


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

namespace netlib {
namespace {

constexpr uint16_t kErrorNotConnected = kErrorBase | 11;
constexpr uint16_t kErrorInternal = kErrorBase | 17;
constexpr uint16_t kErrorAlreadyConnected = kErrorBase | 19;
constexpr uint16_t kErrorClosed = kErrorBase | 20;
constexpr uint16_t kErrorWrongType = kErrorBase | 22;
constexpr uint16_t kErrorNoSocket = kErrorBase | 33;
constexpr uint16_t kErrorUnknownProtocol = kErrorBase | 43;
constexpr uint16_t kErrorWouldBlock = kErrorBase | 47;
constexpr uint16_t kErrorAlreadyPending = kErrorBase | 48;
constexpr uint16_t kErrorDnsUnreachable = kErrorBase | 59;
constexpr uint16_t kErrorDnsFailure = kErrorBase | 61;
constexpr uint16_t kErrorDnsNoName = kErrorBase | 62;
constexpr uint16_t kErrorDnsRefused = kErrorBase | 64;
constexpr uint16_t kErrorNoRoute = kErrorBase | 75;
constexpr uint16_t kLevelTcp = 6;
constexpr uint16_t kLevelSocket = 0xffff;
constexpr uint16_t kTcpNoDelay = 1;
constexpr uint16_t kSocketLinger = 0x0080;
constexpr uint16_t kNonBlocking = 0x2000;

struct Slot {
    int fd{-1};
    bool nonBlocking{false};
};

std::array<Slot, 32> slots;

uint16_t MapErrno(int value) {
    if (value == EWOULDBLOCK || value == EAGAIN || value == EINPROGRESS)
        return kErrorWouldBlock;

    switch (value) {
        case EALREADY:
            return kErrorAlreadyPending;
        case ENOTSOCK:
            return kErrorNoSocket;
        case ENOPROTOOPT:
        case EPROTONOSUPPORT:
            return kErrorUnknownProtocol;
        case ESOCKTNOSUPPORT:
        case EOPNOTSUPP:
            return kErrorWrongType;
        case EISCONN:
            return kErrorAlreadyConnected;
        case ENOTCONN:
            return kErrorNotConnected;
        case ETIMEDOUT:
        case ECONNREFUSED:
            return kErrorTimeout;
        case ECONNABORTED:
        case ECONNRESET:
        case EPIPE:
            return kErrorClosed;
        case EHOSTUNREACH:
        case ENETUNREACH:
            return kErrorNoRoute;
        default:
            return kErrorInternal;
    }
}

uint16_t MapGai(int value) {
    switch (value) {
        case EAI_NONAME:
            return kErrorDnsNoName;
        case EAI_AGAIN:
            return kErrorDnsFailure;
        case EAI_FAIL:
            return kErrorDnsRefused;
        default:
            return kErrorDnsUnreachable;
    }
}

Slot* GetSlot(int16_t handle) {
    return handle > 0 && static_cast<size_t>(handle) < slots.size() && slots[handle].fd >= 0
               ? &slots[handle]
               : nullptr;
}

int16_t AddSlot(int fd) {
    for (size_t i = 1; i < slots.size(); ++i) {
        if (slots[i].fd >= 0) continue;
        slots[i].fd = fd;
        return static_cast<int16_t>(i);
    }

    return -1;
}

int MessageFlags(uint16_t flags) {
    return ((flags & 1) ? MSG_OOB : 0) | ((flags & 2) ? MSG_PEEK : 0) |
           ((flags & 4) ? MSG_DONTROUTE : 0);
}

int WaitFor(Slot& slot, bool writing, int32_t ticks) {
    if (slot.nonBlocking || ticks < 0) return 1;

    fd_set descriptors;
    FD_ZERO(&descriptors);
    FD_SET(slot.fd, &descriptors);
    timeval timeout{ticks / 100, (ticks % 100) * 10000};

    return select(slot.fd + 1, writing ? nullptr : &descriptors,
                  writing ? &descriptors : nullptr, nullptr, &timeout);
}

}  // namespace

void Reset() {
    for (auto& slot : slots) {
        if (slot.fd >= 0) close(slot.fd);
        slot = Slot{};
    }
}

int16_t SocketOpen(int domain, int type, int protocol, uint16_t& error) {
    if (domain != 2 || (type != 1 && type != 2)) {
        error = kErrorParam;
        return -1;
    }

    const int fd = socket(AF_INET, type == 1 ? SOCK_STREAM : SOCK_DGRAM, protocol);
    if (fd < 0) {
        error = MapErrno(errno);
        return -1;
    }

    const int16_t handle = AddSlot(fd);
    if (handle < 0) {
        close(fd);
        error = kErrorNoSockets;
        return -1;
    }

    error = 0;
    return handle;
}

int16_t SocketClose(int16_t handle, uint16_t& error) {
    Slot* slot = GetSlot(handle);
    if (!slot) {
        error = kErrorSocketNotOpen;
        return -1;
    }

    close(slot->fd);
    *slot = Slot{};
    error = 0;
    return 0;
}

int16_t OptionSet(int16_t handle, uint16_t level, uint16_t option, bool value,
                  uint16_t valueLength, uint16_t lingerSeconds, uint16_t& error) {
    Slot* slot = GetSlot(handle);
    if (!slot) {
        error = kErrorSocketNotOpen;
        return -1;
    }

    const int enabled = value;
    if (level == kLevelSocket && option == kNonBlocking) {
        const int flags = fcntl(slot->fd, F_GETFL, 0);
        if (flags >= 0 &&
            fcntl(slot->fd, F_SETFL, enabled ? flags | O_NONBLOCK : flags & ~O_NONBLOCK) == 0) {
            slot->nonBlocking = value;
            error = 0;
            return 0;
        }
    } else if (level == kLevelTcp && option == kTcpNoDelay &&
               setsockopt(slot->fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) == 0) {
        error = 0;
        return 0;
    } else if (level == kLevelSocket && option == kSocketLinger && valueLength == 4) {
        linger setting{enabled, lingerSeconds};
        if (setsockopt(slot->fd, SOL_SOCKET, SO_LINGER, &setting, sizeof(setting)) == 0) {
            error = 0;
            return 0;
        }
    } else {
        error = kErrorParam;
        return -1;
    }

    error = MapErrno(errno);
    return -1;
}

int16_t OptionGetError(int16_t handle, uint16_t& value, uint16_t& error) {
    Slot* slot = GetSlot(handle);
    if (!slot) {
        error = kErrorSocketNotOpen;
        return -1;
    }

    int socketError = 0;
    socklen_t length = sizeof(socketError);
    if (getsockopt(slot->fd, SOL_SOCKET, SO_ERROR, &socketError, &length) < 0) {
        error = MapErrno(errno);
        return -1;
    }

    value = socketError ? MapErrno(socketError) : 0;
    error = 0;
    return 0;
}

int16_t Bind(int16_t handle, uint16_t family, uint16_t port, uint32_t address,
             uint16_t& error) {
    Slot* slot = GetSlot(handle);
    if (!slot) {
        error = kErrorSocketNotOpen;
        return -1;
    }
    if (family != 2) {
        error = kErrorParam;
        return -1;
    }

    sockaddr_in hostAddress{};
    hostAddress.sin_family = AF_INET;
    hostAddress.sin_port = port;
    hostAddress.sin_addr.s_addr = address;
    if (bind(slot->fd, reinterpret_cast<sockaddr*>(&hostAddress), sizeof(hostAddress)) == 0) {
        error = 0;
        return 0;
    }

    error = MapErrno(errno);
    return -1;
}

int16_t Connect(int16_t handle, uint16_t family, uint16_t port, uint32_t address,
                uint16_t& error) {
    Slot* slot = GetSlot(handle);
    if (!slot) {
        error = kErrorSocketNotOpen;
        return -1;
    }
    if (family != 2) {
        error = kErrorParam;
        return -1;
    }

    sockaddr_in hostAddress{};
    hostAddress.sin_family = AF_INET;
    hostAddress.sin_port = port;
    hostAddress.sin_addr.s_addr = address;
    if (connect(slot->fd, reinterpret_cast<sockaddr*>(&hostAddress), sizeof(hostAddress)) == 0) {
        error = 0;
        return 0;
    }

    error = MapErrno(errno);
    return -1;
}

int16_t Send(int16_t handle, const void* buffer, uint16_t length, uint16_t flags,
             int32_t timeout, uint16_t family, uint16_t port, uint32_t address,
             uint16_t& error) {
    Slot* slot = GetSlot(handle);
    if (!slot) {
        error = kErrorSocketNotOpen;
        return -1;
    }
    if (!buffer && length) {
        error = kErrorParam;
        return -1;
    }

    const int ready = WaitFor(*slot, true, timeout);
    if (ready <= 0) {
        error = ready == 0 ? kErrorTimeout : MapErrno(errno);
        return -1;
    }

    ssize_t count;
    if (family != 0) {
        sockaddr_in destination{};
        destination.sin_family = AF_INET;
        destination.sin_port = port;
        destination.sin_addr.s_addr = address;
        count = sendto(slot->fd, buffer, length, MessageFlags(flags),
                       reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
    } else {
        count = send(slot->fd, buffer, length, MessageFlags(flags));
    }
    if (count < 0) {
        error = MapErrno(errno);
        return -1;
    }

    error = 0;
    return static_cast<int16_t>(count);
}

int16_t Receive(int16_t handle, void* buffer, uint16_t length, uint16_t flags,
                int32_t timeout, uint16_t family, uint16_t& outFamily, uint16_t& outPort,
                uint32_t& outAddress, uint16_t& error) {
    Slot* slot = GetSlot(handle);
    if (!slot) {
        error = kErrorSocketNotOpen;
        return -1;
    }
    if (!buffer && length) {
        error = kErrorParam;
        return -1;
    }

    const int ready = WaitFor(*slot, false, timeout);
    if (ready <= 0) {
        error = ready == 0 ? kErrorTimeout : MapErrno(errno);
        return -1;
    }

    ssize_t count;
    if (family != 0) {
        sockaddr_in source{};
        socklen_t sourceLength = sizeof(source);
        count = recvfrom(slot->fd, buffer, length, MessageFlags(flags),
                         reinterpret_cast<sockaddr*>(&source), &sourceLength);
        outFamily = source.sin_family;
        outPort = source.sin_port;
        outAddress = source.sin_addr.s_addr;
    } else {
        count = recv(slot->fd, buffer, length, MessageFlags(flags));
    }
    if (count < 0) {
        error = MapErrno(errno);
        return -1;
    }

    error = 0;
    return static_cast<int16_t>(count);
}

int16_t Select(uint32_t& reads, uint32_t& writes, uint32_t& excepts, bool useReads,
               bool useWrites, bool useExcepts, int32_t timeout, uint16_t& error) {
    fd_set hostReads, hostWrites, hostExcepts;
    FD_ZERO(&hostReads);
    FD_ZERO(&hostWrites);
    FD_ZERO(&hostExcepts);
    int maxFd = -1;

    for (size_t handle = 1; handle < slots.size(); ++handle) {
        if (slots[handle].fd < 0) continue;
        const uint32_t bit = uint32_t{1} << handle;
        if (reads & bit) FD_SET(slots[handle].fd, &hostReads);
        if (writes & bit) FD_SET(slots[handle].fd, &hostWrites);
        if (excepts & bit) FD_SET(slots[handle].fd, &hostExcepts);
        if ((reads | writes | excepts) & bit) maxFd = std::max(maxFd, slots[handle].fd);
    }

    timeval hostTimeout{timeout > 0 ? timeout / 100 : 0,
                        timeout > 0 ? (timeout % 100) * 10000 : 0};
    const int count =
        select(maxFd + 1, useReads ? &hostReads : nullptr, useWrites ? &hostWrites : nullptr,
               useExcepts ? &hostExcepts : nullptr, timeout < 0 ? nullptr : &hostTimeout);
    if (count < 0) {
        error = MapErrno(errno);
        return -1;
    }

    uint32_t readyReads = 0, readyWrites = 0, readyExcepts = 0;
    for (size_t handle = 1; handle < slots.size(); ++handle) {
        if (slots[handle].fd < 0) continue;
        const uint32_t bit = uint32_t{1} << handle;
        if ((reads & bit) && FD_ISSET(slots[handle].fd, &hostReads)) readyReads |= bit;
        if ((writes & bit) && FD_ISSET(slots[handle].fd, &hostWrites)) readyWrites |= bit;
        if ((excepts & bit) && FD_ISSET(slots[handle].fd, &hostExcepts)) readyExcepts |= bit;
    }

    reads = readyReads;
    writes = readyWrites;
    excepts = readyExcepts;
    error = 0;
    return static_cast<int16_t>(count);
}

bool GetHostByName(const std::string& name, uint32_t& address, uint16_t& error) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const int status = getaddrinfo(name.c_str(), nullptr, &hints, &result);
    if (status || !result) {
        if (result) freeaddrinfo(result);
        error = MapGai(status);
        return false;
    }

    address = reinterpret_cast<sockaddr_in*>(result->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(result);
    error = 0;
    return true;
}

}  // namespace netlib

#endif  // _WIN32 || __EMSCRIPTEN__
