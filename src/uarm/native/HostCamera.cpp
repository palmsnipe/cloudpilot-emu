#include "HostCamera.h"

#ifdef __APPLE__

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include <mutex>

class HostCamera::Impl {
   public:
    void StoreFrame(CVPixelBufferRef pixelBuffer) {
        if (CVPixelBufferLockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
            return;

        const size_t width = CVPixelBufferGetWidth(pixelBuffer);
        const size_t height = CVPixelBufferGetHeight(pixelBuffer);
        const size_t sourcePitch = CVPixelBufferGetBytesPerRow(pixelBuffer);
        const auto* source = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(pixelBuffer));
        if (!source) {
            CVPixelBufferUnlockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly);
            return;
        }

        std::lock_guard<std::mutex> lock(mutex);
        frame.width = static_cast<uint32_t>(width);
        frame.height = static_cast<uint32_t>(height);
        frame.pitch = static_cast<uint32_t>(width * 3);
        frame.pixels.resize(frame.pitch * height);

        for (size_t y = 0; y < height; y++) {
            const uint8_t* sourceRow = source + y * sourcePitch;
            uint8_t* destination = frame.pixels.data() + y * frame.pitch;

            for (size_t x = 0; x < width; x++) {
                destination[3 * x] = sourceRow[4 * x + 2];
                destination[3 * x + 1] = sourceRow[4 * x + 1];
                destination[3 * x + 2] = sourceRow[4 * x];
            }
        }

        CVPixelBufferUnlockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly);

        frameReady = true;
    }

    AVCaptureSession* session{nil};
    AVCaptureVideoDataOutput* output{nil};
    id delegate{nil};
    dispatch_queue_t queue{nullptr};
    std::mutex mutex;
    HostCameraFrame frame;
    bool frameReady{false};
};

typedef void (^HostCameraFrameHandler)(CVPixelBufferRef pixelBuffer);

@interface HostCameraDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
- (instancetype)initWithFrameHandler:(HostCameraFrameHandler)frameHandler;
@end

@implementation HostCameraDelegate {
    HostCameraFrameHandler frameHandler;
}

- (instancetype)initWithFrameHandler:(HostCameraFrameHandler)handler {
    self = [super init];
    if (self) frameHandler = [handler copy];

    return self;
}

- (void)captureOutput:(AVCaptureOutput*)output
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
           fromConnection:(AVCaptureConnection*)connection {
    CVPixelBufferRef pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (pixelBuffer) frameHandler(pixelBuffer);
}

@end

HostCamera::HostCamera() : impl(std::make_unique<Impl>()) {}

HostCamera::~HostCamera() {
    if (impl->session.running) [impl->session stopRunning];
    if (impl->output) [impl->output setSampleBufferDelegate:nil queue:nullptr];
    if (impl->queue)
        dispatch_sync(impl->queue, ^{
        });
}

bool HostCamera::Start(std::string& error) {
    @autoreleasepool {
        AVAuthorizationStatus authorization =
            [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
        if (authorization == AVAuthorizationStatusNotDetermined) {
            dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
            __block BOOL granted = NO;
            [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo
                                    completionHandler:^(BOOL allowed) {
                                      granted = allowed;
                                      dispatch_semaphore_signal(semaphore);
                                    }];
            dispatch_semaphore_wait(semaphore, DISPATCH_TIME_FOREVER);
            authorization = granted ? AVAuthorizationStatusAuthorized : AVAuthorizationStatusDenied;
        }
        if (authorization != AVAuthorizationStatusAuthorized) {
            error = "camera access was not granted";
            return false;
        }

        AVCaptureDevice* device =
            [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
        if (!device) {
            error = "no host camera is available";
            return false;
        }

        NSError* inputError = nil;
        AVCaptureDeviceInput* input =
            [AVCaptureDeviceInput deviceInputWithDevice:device error:&inputError];
        if (!input) {
            error = inputError.localizedDescription.UTF8String;
            return false;
        }

        impl->session = [[AVCaptureSession alloc] init];
        impl->session.sessionPreset = AVCaptureSessionPreset640x480;
        if (![impl->session canAddInput:input]) {
            error = "the host camera cannot be used as a capture input";
            return false;
        }
        [impl->session addInput:input];

        impl->output = [[AVCaptureVideoDataOutput alloc] init];
        impl->output.alwaysDiscardsLateVideoFrames = YES;
        impl->output.videoSettings = @{
            (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)
        };
        if (![impl->session canAddOutput:impl->output]) {
            error = "the host camera cannot provide video frames";
            return false;
        }
        [impl->session addOutput:impl->output];

        impl->queue =
            dispatch_queue_create("com.cloudpilot-emu.host-camera", DISPATCH_QUEUE_SERIAL);
        Impl* camera = impl.get();
        impl->delegate = [[HostCameraDelegate alloc]
            initWithFrameHandler:^(CVPixelBufferRef pixelBuffer) {
              camera->StoreFrame(pixelBuffer);
            }];
        [impl->output setSampleBufferDelegate:impl->delegate queue:impl->queue];
        [impl->session startRunning];

        if (impl->session.running) return true;

        error = "the host camera capture session did not start";
        return false;
    }
}

bool HostCamera::TakeFrame(HostCameraFrame& frame) {
    std::lock_guard<std::mutex> lock(impl->mutex);
    if (!impl->frameReady) return false;

    std::swap(frame, impl->frame);
    impl->frameReady = false;
    return true;
}

#else

class HostCamera::Impl {};

HostCamera::HostCamera() : impl(std::make_unique<Impl>()) {}
HostCamera::~HostCamera() = default;

bool HostCamera::Start(std::string& error) {
    error = "live camera input is currently supported only on macOS";
    return false;
}

bool HostCamera::TakeFrame(HostCameraFrame& frame) { return false; }

#endif
