#ifndef _UARM_NETLIB_BACKEND_H_
#define _UARM_NETLIB_BACKEND_H_

#include <cstddef>
#include <cstdint>
#include <string>

namespace netlib {

constexpr uint16_t kErrorBase = 0x1200;
constexpr uint16_t kErrorParam = kErrorBase | 4;
constexpr uint16_t kErrorInternal = kErrorBase | 17;
constexpr uint16_t kErrorNoSockets = kErrorBase | 5;
constexpr uint16_t kErrorSocketNotOpen = kErrorBase | 8;
constexpr uint16_t kErrorTimeout = kErrorBase | 18;

void Reset();

int16_t SocketOpen(int domain, int type, int protocol, uint16_t& error);
int16_t SocketClose(int16_t handle, uint16_t& error);
int16_t OptionSet(int16_t handle, uint16_t level, uint16_t option, bool value,
                  uint16_t valueLength, uint16_t lingerSeconds, uint16_t& error);
int16_t OptionGetError(int16_t handle, uint16_t& value, uint16_t& error);
int16_t Bind(int16_t handle, uint16_t family, uint16_t port, uint32_t address,
             uint16_t& error);
int16_t Connect(int16_t handle, uint16_t family, uint16_t port, uint32_t address,
                uint16_t& error);
int16_t Send(int16_t handle, const void* buffer, uint16_t length, uint16_t flags,
             int32_t timeout, uint16_t family, uint16_t port, uint32_t address,
             uint16_t& error);
int16_t Receive(int16_t handle, void* buffer, uint16_t length, uint16_t flags,
                int32_t timeout, uint16_t family, uint16_t& outFamily, uint16_t& outPort,
                uint32_t& outAddress, uint16_t& error);
int16_t Select(uint32_t& reads, uint32_t& writes, uint32_t& excepts, bool useReads,
               bool useWrites, bool useExcepts, int32_t timeout, uint16_t& error);
bool GetHostByName(const std::string& name, uint32_t& address, uint16_t& error);

}  // namespace netlib

#endif
