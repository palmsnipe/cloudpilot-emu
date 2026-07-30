#pragma GCC diagnostic ignored "-Wmultichar"

#include <SDL.h>
#include <SDL_image.h>
#include <unistd.h>

#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "Cli.h"
#include "Commands.h"
#include "FileUtil.h"
#include "HostCamera.h"
#include "Logging.h"
#include "MainLoop.h"
#include "Rotation.h"
#include "SdlAudioDriver.h"
#include "SdlEventHandler.h"
#include "SdlMicDriver.h"
#include "SdlRenderer.h"
#include "SoC.h"
#include "argparse.h"
#include "audio_queue.h"
#include "buffer.h"
#include "cputil.h"
#include "device.h"
#include "md5.h"
#include "netlib.h"
#include "rom_info5.h"
#include "sdcard.h"
#include "session/session_file5.h"
#include "syscall_dispatch.h"
#include "system_state.h"

using namespace std;

struct Options {
    string norOrSession;
    optional<string> nand;
    optional<string> sd;
    optional<unsigned int> gdbPort;
    unsigned int mips;
    bool disableAudio;
    optional<string> script;
    optional<unsigned int> ramSize;
    bool smallWindow;
    bool netNative;
    bool traceNetlib;
    string device;
    optional<string> cameraImage;
    bool cameraLive;
    optional<string> microphoneFile;
    bool microphoneLive;
};

namespace {
    // Video encoding can briefly monopolize the emulation thread. Keep enough
    // PCM queued for those bursts so camera shutter sounds are not cut apart.
    constexpr size_t AUDIO_QUEUE_SIZE = 44100 / MAIN_LOOP_FPS * 30;
    constexpr size_t NAND_SIZE = 34603008;

    Rotation systemOrientationToWindowRotation(uint16_t orientation) {
        switch (orientation) {
            case 2:
                return Rotation::landscape_90;

            case 3:
                return Rotation::portrait_180;

            case 4:
                return Rotation::landscape_270;

            default:
                return Rotation::portrait_0;
        }
    }

    int windowWidth(DeviceDisplayConfiguration& displayConfiguration, Rotation rotation) {
        switch (rotation) {
            case Rotation::landscape_90:
            case Rotation::landscape_270:
                return displayConfiguration.height + displayConfiguration.graffitiHeight;

            default:
                return displayConfiguration.width;
        }
    }

    int windowHeight(DeviceDisplayConfiguration& displayConfiguration, Rotation rotation) {
        switch (rotation) {
            case Rotation::landscape_90:
            case Rotation::landscape_270:
                return displayConfiguration.width;

            default:
                return displayConfiguration.height + displayConfiguration.graffitiHeight;
        }
    }

    SDL_Window* initSdl(DeviceDisplayConfiguration& displayConfiguration, int scale,
                        Rotation rotation) {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO) < 0) {
            cerr << "could not initialize SDL: " << SDL_GetError() << endl;
            return nullptr;
        }

        IMG_Init(IMG_INIT_PNG);
        SDL_StartTextInput();
        SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

        atexit(SDL_Quit);

        auto window = SDL_CreateWindow("cp-uarm", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       scale * windowWidth(displayConfiguration, rotation),
                                       scale * windowHeight(displayConfiguration, rotation),
                                       SDL_WINDOW_ALLOW_HIGHDPI);

        return window;
    }

    void sdlResizeWindow(SDL_Window* window, DeviceDisplayConfiguration& displayConfiguration,
                         int scale, Rotation rotation) {
        SDL_SetWindowSize(window, scale * windowWidth(displayConfiguration, rotation),
                          scale * windowHeight(displayConfiguration, rotation));
    }

    bool configureCameraImage(SoC* soc, const string& path) {
        SDL_Surface* loaded = IMG_Load(path.c_str());
        if (!loaded) {
            cerr << "failed to load camera image: " << IMG_GetError() << endl;
            return false;
        }

        SDL_Surface* rgb = SDL_ConvertSurfaceFormat(loaded, SDL_PIXELFORMAT_RGB24, 0);
        SDL_FreeSurface(loaded);
        if (!rgb) {
            cerr << "failed to convert camera image: " << SDL_GetError() << endl;
            return false;
        }

        if (SDL_MUSTLOCK(rgb) && SDL_LockSurface(rgb) != 0) {
            cerr << "failed to access camera image: " << SDL_GetError() << endl;
            SDL_FreeSurface(rgb);
            return false;
        }

        const bool configured =
            socSetCameraImage(soc, static_cast<const uint8_t*>(rgb->pixels), rgb->w, rgb->h,
                              rgb->pitch);
        if (SDL_MUSTLOCK(rgb)) SDL_UnlockSurface(rgb);
        if (configured)
            cerr << "camera image loaded: " << rgb->w << "x" << rgb->h << endl;
        else
            cerr << "camera image is only supported by camera-equipped devices" << endl;

        SDL_FreeSurface(rgb);
        return configured;
    }

    void copy(Buffer& buffer, size_t size, const void* data) {
        if (size == 0 || data == nullptr) {
            buffer.data = nullptr;
            buffer.size = 0;

            return;
        }

        buffer.data = malloc(size);
        buffer.size = size;

        memcpy(buffer.data, data, size);
    }

    bool readSession(const Options& options, Buffer& nor, Buffer& nand, Buffer& ram,
                     Buffer& savestate, uint32_t& ramSize, DeviceType5& sessionDeviceType) {
        SessionFile5 sessionFile;
        sessionDeviceType = deviceTypeInvalid;

        size_t norOrSessionLen{0};
        unique_ptr<uint8_t[]> norOrSessionData;
        if (!util::ReadFile(options.norOrSession, norOrSessionData, norOrSessionLen)) return false;

        if (SessionFile5::IsSessionFile(norOrSessionLen, norOrSessionData.get()) &&
            sessionFile.Deserialize(norOrSessionLen, norOrSessionData.get())) {
            if (options.nand) {
                cerr << "separate NAND image cannot be used with session file" << endl;
                return false;
            }

            ramSize = sessionFile.GetRamSize();
            sessionDeviceType = static_cast<DeviceType5>(sessionFile.GetDeviceId());
            copy(nor, sessionFile.GetNorSize(), sessionFile.GetNor());
            copy(nand, sessionFile.GetNandSize(), sessionFile.GetNand());
            copy(ram, sessionFile.GetMemorySize(), sessionFile.GetMemory());
            copy(savestate, sessionFile.GetSavestateSize(), sessionFile.GetSavestate());
        } else {
            size_t nandLen{0};
            unique_ptr<uint8_t[]> nandData;

            if (options.nand) {
                if (!util::ReadFile(options.nand, nandData, nandLen)) return false;
            } else {
                nandLen = options.device == "tx" ? deviceGetNandSize(deviceTypeTX) : NAND_SIZE;
                nandData = make_unique<uint8_t[]>(nandLen);
                memset(nandData.get(), 0xff, nandLen);
            }

            ramSize = 0;

            nor.size = norOrSessionLen;
            nor.data = norOrSessionData.release();

            nand.size = nandLen;
            nand.data = nandData.release();

            ram.size = savestate.size = 0;
            ram.data = savestate.data = nullptr;
        }

        return true;
    }

    bool run(const Options& options) {
        if (options.mips == 0) {
            cerr << "MIPS must be finite" << endl;
            return false;
        }

        Buffer nor, nand, memory, savestate;
        uint32_t ramSize{0};
        DeviceType5 sessionDeviceType{deviceTypeInvalid};

        if (!readSession(options, nor, nand, memory, savestate, ramSize, sessionDeviceType))
            return false;

        RomInfo5 romInfo(reinterpret_cast<uint8_t*>(nor.data), nor.size);
        cerr << romInfo;

        DeviceType5 deviceType = sessionDeviceType == deviceTypeInvalid
                                     ? romInfo.GetDeviceType()
                                     : sessionDeviceType;
        if (options.device == "zire72") deviceType = deviceTypeZire72;
        if (options.device == "tx") deviceType = deviceTypeTX;

        if ((options.device == "auto" && sessionDeviceType == deviceTypeInvalid &&
             !romInfo.IsValid()) ||
            deviceType == DeviceType5::deviceTypeInvalid)
            return false;

        if (options.ramSize) {
            if (ramSize == 0) {
                ramSize = *options.ramSize << 20;
            } else {
                cerr << "cannot specify RAM size for an existing session" << endl;
                return false;
            }
        }

        if (ramSize == 0)
            ramSize = deviceType == deviceTypeZire72 || deviceType == deviceTypeTX
                          ? deviceGetDefaultRamSize(deviceType)
                          : romInfo.GetRecommendedRamSize();

        if (!deviceSupportsRamSize(ramSize)) {
            cerr << "unsupported RAM size: " << ramSize << " bytes" << endl;
            return false;
        }

        cerr << "using RAM size: " << ramSize << " bytes" << endl << endl;

        if (deviceNeedsNand(deviceType) && nand.size != deviceGetNandSize(deviceType)) {
            cerr << "invalid NAND size; expected " << deviceGetNandSize(deviceType) << " bytes"
                 << endl;
            return false;
        }

        size_t sdLen{0};
        unique_ptr<uint8_t[]> sdData;
        if (options.sd && !util::ReadFile(options.sd, sdData, sdLen)) return false;

        if (sdData) {
            if (sdLen % SD_SECTOR_SIZE) {
                cout << "sd card image has bad size" << endl;
                return false;
            }

            string key = md5(sdData.get(), sdLen);
            sdCardInitializeWithData(sdLen / SD_SECTOR_SIZE, sdData.release(), key.c_str());
        }

        SoC* soc = socInit(deviceType, ramSize, nor.data, nor.size,
                           reinterpret_cast<uint8_t*>(nand.data), nand.size,
                           options.gdbPort.value_or(0), deviceGetSocRev(deviceType));

        if (memory.data && memory.size > socGetMemoryData(soc).size) {
            cerr << "RAM size mismatch" << endl;
            return false;
        }

        if (memory.data) {
            memcpy(socGetMemoryData(soc).data, memory.data, memory.size);
            free(memory.data);
            socPatchPaceFromRam(soc);
        }

        if (!socLoad(soc, savestate.size, savestate.data)) {
            cerr << "failed to restore savestate" << endl;
        }

        if (savestate.data) free(savestate.data);

        if (socSdInserted(soc)) {
            if (!socSdRemount(soc)) {
                cerr << "failed to remount SD card" << endl;
                sdCardReset();
            }
        } else if (sdCardInitialized()) {
            socSdInsert(soc);
        }

        uint16_t netRefNum = 0xffff;
        if (options.netNative &&
            !syscall68k_SysLibFindByName(socGetSyscallDispatch(soc), "Net.lib", &netRefNum)) {
            cerr << "could not locate Net.lib in the restored Palm OS session" << endl;
            return false;
        }
        const uint32_t nativeNetlibCode =
            options.netNative
                ? syscall68k_GetResourcePointer(socGetSyscallDispatch(soc), 0x6c696272,
                                                0x6e65746c, 0x616d6463, 0)
                : 0;
        const bool nativeNetlibConfigured =
            netlibConfigure(options.netNative, options.traceNetlib, netRefNum, socGetCpu(soc),
                            nativeNetlibCode);
        if (options.netNative)
            cerr << "native NetLib redirection enabled for refnum " << netRefNum << endl;
        if (options.netNative && !nativeNetlibConfigured)
            cerr << "native ARM NetLib entry points were not discovered" << endl;

        AudioQueue* audioQueue = audioQueueCreate(AUDIO_QUEUE_SIZE);
        socSetAudioQueue(soc, audioQueue);

        MainLoop mainLoop(soc);
        mainLoop.SetCyclesPerSecondLimit(options.mips * 1000000);

        DeviceDisplayConfiguration displayConfiguration;
        deviceGetDisplayConfiguration(deviceType, &displayConfiguration);

        uint16_t systemOrientation =
            systemStateGetOrientation(socGetSystemState(soc));
        Rotation rotation = socGetDeviceType(soc) == deviceTypeTX
                                ? systemOrientationToWindowRotation(systemOrientation)
                                : Rotation::portrait_0;
        const int scale = options.smallWindow ? 1 : 2;

        SDL_Window* window = initSdl(displayConfiguration, scale, rotation);
        if (!window) {
            cerr << "failed to init SDL" << endl;
            return false;
        }
        if ((options.cameraImage || options.cameraLive) && deviceType != deviceTypeZire72) {
            cerr << "camera input is only supported on the Zire 72" << endl;
            return false;
        }
        if (options.cameraImage && options.cameraLive) {
            cerr << "--camera-image and --camera-live cannot be used together" << endl;
            return false;
        }
        if (options.cameraImage && !configureCameraImage(soc, *options.cameraImage)) return false;

        if ((options.microphoneFile || options.microphoneLive) &&
            deviceType != deviceTypeZire72) {
            cerr << "microphone input is only supported on the Zire 72" << endl;
            return false;
        }
        if (options.microphoneFile && options.microphoneLive) {
            cerr << "--microphone-file and --microphone cannot be used together" << endl;
            return false;
        }

        unique_ptr<HostCamera> hostCamera;
        if (options.cameraLive) {
            string error;
            hostCamera = make_unique<HostCamera>();
            if (!hostCamera->Start(error)) {
                cerr << "failed to start live camera: " << error << endl;
                return false;
            }
            cerr << "live camera input enabled" << endl;
        }

        AudioQueue* micQueue{nullptr};
        unique_ptr<SdlMicDriver> micDriver;
        if (options.microphoneFile || options.microphoneLive) {
            string error;
            micQueue = audioQueueCreate(AUDIO_QUEUE_SIZE);
            micDriver = make_unique<SdlMicDriver>(micQueue, AUDIO_QUEUE_SIZE);
            const bool configured = options.microphoneFile
                                        ? micDriver->LoadWav(*options.microphoneFile, error)
                                        : micDriver->StartLive(error);
            if (!configured) {
                cerr << "failed to start microphone input: " << error << endl;
                return false;
            }

            socSetMicQueue(soc, micQueue);
            socSetPcmInputEnabled(soc, true);
            cerr << (options.microphoneFile ? "microphone WAV input enabled"
                                           : "live microphone input enabled")
                 << endl;
        }

        auto sdlRenderer = make_unique<SdlRenderer>(window, soc, scale, rotation);
        SdlEventHandler sdlEventHandler(soc, scale, displayConfiguration, rotation);

        SdlAudioDriver audioDriver(soc, audioQueue);
        if (!options.disableAudio) audioDriver.Start();

        commands::Register();
        cli::Start(options.script);
        commands::Context commandContext{
            .soc = soc,
            .mainLoop = mainLoop,
            .audioDriver = audioDriver,
            .renderer = sdlRenderer.get(),
            .rotation = rotation};

        uint64_t lastSpeedDump = timestampUsec();
        HostCameraFrame hostCameraFrame;

        while (true) {
            uint64_t now = timestampUsec();

            if (micDriver) micDriver->Pump();
            if (!options.disableAudio) socSetPcmSuspended(soc, audioDriver.GetAudioBackpressure());

            mainLoop.Cycle(now);
            socSyncOrientation(soc);
            if (socGetDeviceType(soc) == deviceTypeTX) {
                const uint16_t newSystemOrientation =
                    systemStateGetOrientation(socGetSystemState(soc));
                if (newSystemOrientation != systemOrientation) {
                    systemOrientation = newSystemOrientation;
                    commandContext.rotation =
                        systemOrientationToWindowRotation(systemOrientation);
                }
            }

            sdlRenderer->Draw(sdlEventHandler.RedrawRequested());
            sdlEventHandler.ClearRedrawRequested();

            sdlEventHandler.HandleEvents();
            if (sdlEventHandler.QuitRequested()) break;
            if (const auto droppedFile = sdlEventHandler.TakeDroppedFile()) {
                if (deviceType != deviceTypeZire72)
                    cerr << "camera images are only supported on the Zire 72" << endl;
                else if (configureCameraImage(soc, *droppedFile))
                    hostCamera.reset();
            }

            if (hostCamera && hostCamera->TakeFrame(hostCameraFrame))
                socSetCameraImage(soc, hostCameraFrame.pixels.data(), hostCameraFrame.width,
                                  hostCameraFrame.height, hostCameraFrame.pitch);

            if (now - lastSpeedDump > 1000000) {
                const uint64_t currentIps = mainLoop.GetCurrentIps();
                const uint64_t currentIpsMax = mainLoop.GetCurrentIpsMax();
                lastSpeedDump = now;

                ostringstream s;
                s << "cp-uarm @ " << fixed << setprecision(2)
                  << static_cast<float>(currentIps) / 1000000 << " MIPS, limit "
                  << static_cast<float>(currentIpsMax) / 1000000 << " MIPS -> "
                  << (100 * currentIps) / currentIpsMax << "%" << endl
                  << flush;

                SDL_SetWindowTitle(window, s.str().c_str());
            }

            const int64_t timesliceRemaining =
                mainLoop.GetTimesliceSizeUsec() - static_cast<int64_t>(timestampUsec() - now);

            commands::ProcessPendingInput(commandContext);
            if (cli::Execute(&commandContext)) break;

            if (commandContext.rotation != rotation) {
                rotation = commandContext.rotation;

                sdlRenderer.reset();
                sdlResizeWindow(window, displayConfiguration, scale, rotation);

                sdlRenderer = make_unique<SdlRenderer>(window, soc, scale, rotation);
                commandContext.renderer = sdlRenderer.get();
                sdlEventHandler.SetRotation(rotation);

                socSetFramebufferDirty(soc);
            }

            if (timesliceRemaining > 10) usleep(timesliceRemaining);
        }

        audioDriver.Pause();
        socSetPcmInputEnabled(soc, false);
        micDriver.reset();
        cli::Stop();
        netlibReset();

        return true;
    }

}  // namespace

int main(int argc, const char** argv) {
    argparse::ArgumentParser program("cp-uarm");

    program.add_description("cp-uarm emulates ARM Palm OS handhelds");

    program.add_argument("nor_or_session").help("NOR rom or saved session").required();

    program.add_argument("--nand", "-n").help("NAND rom file").metavar("<nand file>");

    program.add_argument("--device")
        .help("force device profile (auto, e2, zire72, or tx)")
        .metavar("<device>")
        .default_value(string("auto"));

    program.add_argument("--sd", "-s").help("SD card file").metavar("<SD card file>");

    program.add_argument("--ram-size")
        .help("RAM size in MB (16 or 32)")
        .metavar("<size>")
        .scan<'u', unsigned int>();
    ;

    program.add_argument("--no-sound", "-q")
        .help("start with audio off")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--net-native")
        .help("redirect Palm NetLib TCP sockets to native host sockets")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--trace-netlib")
        .help("trace redirected NetLib calls")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--gdb")
        .help("listen for GDB")
        .metavar("<port>")
        .scan<'u', unsigned int>();

    program.add_argument("--mips")
        .help("target speed in MIPS")
        .metavar("<mips>")
        .scan<'u', unsigned int>()
        .default_value(100u);

    program.add_argument("--small-window")
        .help("use small window")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--script").help("execute script on startup").metavar("<script file>");

    program.add_argument("--camera-image")
        .help("use a PNG or JPEG as the Zire 72 camera image")
        .metavar("<image file>");

    program.add_argument("--camera-live")
        .help("use the host camera as the Zire 72 camera input")
        .default_value(false)
        .implicit_value(true);

    program.add_argument("--microphone-file")
        .help("use a WAV file as the Zire 72 microphone input")
        .metavar("<WAV file>");

    program.add_argument("--microphone")
        .help("use the host microphone as the Zire 72 microphone input")
        .default_value(false)
        .implicit_value(true);

    try {
        program.parse_args(argc, argv);
    } catch (const invalid_argument& e) {
        cerr << "invalid argument" << endl << endl;
        cerr << program;

        exit(1);
    } catch (const runtime_error& e) {
        cerr << e.what() << endl << endl;
        cerr << program;

        exit(1);
    }

    Options options = {.norOrSession = program.get("nor_or_session"),
                       .nand = program.present("--nand"),
                       .sd = program.present("--sd"),
                       .gdbPort = program.present<unsigned int>("--gdb"),
                       .mips = program.get<unsigned int>("--mips"),
                       .disableAudio = program.get<bool>("--no-sound"),
                       .script = program.present("--script"),
                       .ramSize = program.present<unsigned int>("--ram-size"),
                       .smallWindow = program.get<bool>("--small-window"),
                       .netNative = program.get<bool>("--net-native"),
                       .traceNetlib = program.get<bool>("--trace-netlib"),
                       .device = program.get<string>("--device"),
                       .cameraImage = program.present("--camera-image"),
                       .cameraLive = program.get<bool>("--camera-live"),
                       .microphoneFile = program.present("--microphone-file"),
                       .microphoneLive = program.get<bool>("--microphone")};

    if (options.device != "auto" && options.device != "e2" && options.device != "zire72" &&
        options.device != "tx") {
        cerr << "unsupported device profile: " << options.device << endl;
        exit(1);
    }

    logEnable();

    if (!run(options)) exit(1);
}
