#ifndef _HOST_CAMERA_H_
#define _HOST_CAMERA_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct HostCameraFrame {
    std::vector<uint8_t> pixels;
    uint32_t width{0};
    uint32_t height{0};
    uint32_t pitch{0};
};

class HostCamera {
   public:
    HostCamera();
    ~HostCamera();

    bool Start(std::string& error);
    bool TakeFrame(HostCameraFrame& frame);

   private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

#endif  // _HOST_CAMERA_H_
