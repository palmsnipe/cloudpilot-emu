#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include "Commands.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "CPEndian.h"
#include "CPU.h"
#include "Cli.h"
#include "FileUtil.h"
#include "SoC.h"
#include "app_launcher.h"
#include "db_backup.h"
#include "db_installer.h"
#include "db_list.h"
#include "md5.h"
#include "netlib.h"
#include "netlib_native.h"
#include "sdcard.h"
#include "session/session_file5.h"
#include "syscall_dispatch.h"
#include "system_state.h"

using namespace std;

namespace {
    Rotation rotate(Rotation rotation) {
        switch (rotation) {
            case Rotation::portrait_0:
                return Rotation::landscape_90;

            case Rotation::landscape_90:
                return Rotation::portrait_180;

            case Rotation::portrait_180:
                return Rotation::landscape_270;

            default:
                return Rotation::portrait_0;
        }
    }

    void CmdSetMips(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        uint32_t mips;
        istringstream s(args[0]);

        s >> mips;

        if (s.fail() || !s.eof()) {
            cout << "invalid argument" << endl;
            return;
        }

        static_cast<commands::Context*>(context)->mainLoop.SetCyclesPerSecondLimit(mips * 1000000);
    }

    void CmdEnableAudio(vector<string> args, cli::CommandEnvironment& env, void* context) {
        static_cast<commands::Context*>(context)->audioDriver.Start();
    }

    void CmdDisableAudio(vector<string> args, cli::CommandEnvironment& env, void* context) {
        static_cast<commands::Context*>(context)->audioDriver.Pause();
    }

    void CmdUnmount(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!sdCardInitialized()) {
            cout << "no sd card mounted" << endl;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->soc->SdEject();
        sdCardReset();
    }

    void CmdMount(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (sdCardInitialized()) {
            cout << "sd card already mounted" << endl;
            return;
        }

        if (args.size() != 1) return env.PrintUsage();

        size_t len{0};
        unique_ptr<uint8_t[]> data;

        if (!util::ReadFile(args[0], data, len)) {
            cout << "failed to read " << args[0];
            return;
        }

        if (len % SD_SECTOR_SIZE) {
            cout << "sd card image has bad size" << endl;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        string key = md5(data.get(), len);

        sdCardInitializeWithData(len / SD_SECTOR_SIZE, data.release(), key.c_str());
        ctx->soc->SdInsert();
    }

    void CmdReset(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->soc->Reset();
    }

    void CmdResetNoExtensions(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->soc->JamKey(keyIdUp, 2000);
        ctx->soc->Reset();
    }

    void CmdResetHard(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->soc->JamKey(keyIdPower, 2000);
        ctx->soc->Reset();
    }

    void CmdRotate(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->rotation = rotate(ctx->rotation);
    }

    void CmdSaveSession(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1 && args.size() != 2) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);

        if (sdCardInitialized()) {
            string key = md5(reinterpret_cast<uint8_t*>(sdCardData().data), sdCardData().size);
            sdCardRekey(key.c_str());
        }

        if (!ctx->soc->Save()) {
            cout << "failed to save state" << endl;
            return;
        }

        SessionFile5 sessionFile;

        const Buffer rom = ctx->soc->GetRomData();
        const Buffer nand = ctx->soc->GetNandData();
        const Buffer memory = ctx->soc->GetMemoryData();
        const Buffer savestate = ctx->soc->GetSavestate();
        const Buffer sd = sdCardData();

        sessionFile.SetDeviceType(static_cast<int32_t>(ctx->soc->GetDeviceType()))
            .SetDisplayMode(static_cast<int32_t>(ctx->soc->GetDisplayMode()))
            .SetRamSize(ctx->soc->GetRamSize())
            .SetNor(rom.size, reinterpret_cast<uint8_t*>(rom.data))
            .SetNand(nand.size, reinterpret_cast<uint8_t*>(nand.data))
            .SetMemory(memory.size, reinterpret_cast<uint8_t*>(memory.data))
            .SetSavestate(savestate.size, reinterpret_cast<uint8_t*>(savestate.data));

        if (!sessionFile.Serialize()) {
            cout << "failed to serialize session" << endl;
            return;
        }

        if (!util::WriteFile(args[0],
                             reinterpret_cast<const uint8_t*>(sessionFile.GetSerializedSession()),
                             sessionFile.GetSerializedSessionSize())) {
            cout << "failed to write session to " << args[0] << endl;
        } else {
            cout << "wrote session to " << args[0] << endl;
        }

        if (args.size() == 2 && sdCardInitialized()) {
            if (!util::WriteFile(args[1], reinterpret_cast<uint8_t*>(sd.data), sd.size)) {
                cout << "failed to write SD image to " << args[1] << endl;
            } else {
                cout << "wrote SD image to " << args[1] << endl;
            }
        }
    }

    void CmdSaveSd(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        if (!sdCardInitialized()) {
            cout << "no SD card mounted" << endl;
            return;
        }

        const Buffer sd = sdCardData();

        if (!util::WriteFile(args[0], reinterpret_cast<uint8_t*>(sd.data), sd.size)) {
            cout << "failed to write SD image to " << args[0] << endl;
        } else {
            cout << "wrote SD image to " << args[0] << endl;
        }
    }

    void CmdDumpMMU(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 0) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->soc->DumpMMU();
    }

    void CmdOsVersion(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 0) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();

        if (!syscallDispatchM68kSupport(sd)) {
            cout << "m68k syscalls not supported" << endl;
            return;
        }

        if (!syscallDispatchPrepare(sd)) {
            cout << "unable to prepare save environment for syscalls" << endl;
            return;
        }

        char version[32];
        const uint32_t ptr = syscall68k_SysGetOsVersionString(sd, SC_EXECUTE_FULL);

        if (!ptr) {
            cout << "failed to retrieve OS version string" << endl;
            return;
        }

        syscallDispatch_strncpy_toHost(sd, version, ptr, sizeof(version));
        version[sizeof(version) - 1] = '\0';

        if (syscall68k_MemPtrFree(sd, SC_EXECUTE_PURE, ptr) != 0) {
            cout << "very bad: failed to release m68k pointer" << endl;
            return;
        }

        cout << version << endl;
    }

    void CmdSetAutoOff(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        uint32_t timeout;
        if (!(istringstream(args[0]) >> timeout)) {
            cout << "invalid timeout" << endl;
            return env.PrintUsage();
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();

        if (!syscallDispatchM68kSupport(sd)) {
            cout << "m68k syscalls not supported" << endl;
            return;
        }

        if (!syscallDispatchPrepare(sd)) {
            cout << "unable to prepare save environment for syscalls" << endl;
            return;
        }

        syscall_SysSetAutoOffTime(sd, SC_EXECUTE_PURE, timeout);
    }

    void CmdInstall(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        size_t len;
        unique_ptr<uint8_t[]> data;
        if (!util::ReadFile(args[0], data, len)) {
            cout << "unable to read " << args[0] << endl;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);

        const auto result = dbInstallerInstall(ctx->soc->GetSyscallDispatch(), len, data.get());

        switch (result) {
            case DB_INSTALL_RESULT_NEEDS_RESET:
                cout << "installation successful, needs reset" << endl;
                break;

            case DB_INSTALL_RESULT_OK:
                cout << "installation successful" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_CORRUPT:
                cout << "database corrupt" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_OOM:
                cout << "out of memory" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_IS_OPEN:
                cout << "db cannot is open and cannot be deleted" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_COULD_NOT_OVERWRITE:
                cout << "unable to overwrite db" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_NOT_SUPPORTED:
                cout << "db installation not supported on this ROM" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_NOT_CURRENTLY_POSSIBLE:
                cout << "db installation not currently possible" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_UNKNOWN:
                cout << "unknown error during installation" << endl;
                break;
        }
    }

    void CmdDbList(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 0) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();

        DbMetadataList metadataList;
        if (!dbListGet(sd, metadataList)) return;

        for (const auto& meta : metadataList) {
            union {
                uint32_t numeric;
                char text[5];
            } type, creator;

            type.text[4] = creator.text[4] = '\0';
            type.numeric = be32toh(meta.type);
            creator.numeric = be32toh(meta.creator);

            printf("ID 0x%08x cardNo %u index %u %s %s %s %s\n", meta.localID, meta.cardNo,
                   meta.index, meta.isRom ? "ROM" : "ram", type.text, creator.text, meta.name);
        }
    }

    void CmdDbExport(vector<string> args, cli::CommandEnvironment& env, void* context, int type) {
        if (args.size() != 1) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();

        DbBackup backup(sd, type);

        if (!backup.Init()) {
            cout << "failed to initialize export" << endl;
            return;
        }

        while (backup.GetState() == DbBackup::STATE_IN_PROGRESS) {
            if (backup.Continue()) {
                if (backup.HasLastProcessedDb()) {
                    cout << "OK " << backup.GetLastProcessedDb() << endl;
                }
            } else {
                cout << "FAILED " << backup.GetLastProcessedDb() << endl;
            }
        }

        cout << endl;

        if (backup.GetState() != DbBackup::STATE_DONE) {
            cout << "export FAILED" << endl;
            return;
        }

        if (util::WriteFile(args[0], reinterpret_cast<const uint8_t*>(backup.GetArchiveData()),
                            backup.GetArchiveSize())) {
            cout << "export written to " << args[0] << endl;
        } else {
            cout << "failed to write export to " << args[0] << endl;
        }
    }

    void CmdDbExportAll(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CmdDbExport(args, env, context, DbBackup::BACKUP_TYPE_EVERYTHING);
    }

    void CmdDbExportRamRom(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CmdDbExport(args, env, context, DbBackup::BACKUP_TYPE_RAM_ROM);
    }

    void CmdDbExportRam(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CmdDbExport(args, env, context, DbBackup::BACKUP_TYPE_RAM);
    }

    void CmdLaunch(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();

        cout << (launchAppByName(sd, args[0].c_str()) ? "launch successful" : "launch failed")
             << endl
             << flush;
    }

    class NativeNetLibHarness {
       public:
        NativeNetLibHarness(SoC* soc) : soc(soc), cpu(soc->GetCpu()) {
            for (unsigned i = 0; i < 16; ++i) savedRegs[i] = cpuGetRegExternal(cpu, i);

            sp = savedRegs[13] - 0x1000;
            errP = sp + 0x40;
            addrP = sp + 0x60;
            bufP = sp + 0x80;
            lenP = sp + 0xa0;
            nameP = sp + 0xc0;
            dnsBufP = sp + 0x100;
            loopP = sp + 0x800;

            write32(loopP, 0xeafffffe);
        }

        ~NativeNetLibHarness() { restore(); }

        bool call(uint32_t entry, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                  uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0,
                  uint32_t a4 = 0) {
            if (!write32(sp, a0) || !write32(sp + 4, a1) || !write32(sp + 8, a2) ||
                !write32(sp + 12, a3) || !write32(sp + 16, a4))
                return false;

            cpuSetReg(cpu, 0, r0);
            cpuSetReg(cpu, 1, r1);
            cpuSetReg(cpu, 2, r2);
            cpuSetReg(cpu, 3, r3);
            cpuSetReg(cpu, 13, sp);
            cpuSetReg(cpu, 14, loopP);
            cpuSetReg(cpu, 15, entry);

            soc->ExecuteInjected(20000, 100000000);
            return true;
        }

        int16_t result() const { return static_cast<int16_t>(cpuGetRegExternal(cpu, 0)); }

        uint32_t rawResult() const { return cpuGetRegExternal(cpu, 0); }

        uint16_t error() const {
            uint16_t value = 0;
            read16(errP, value);
            return value;
        }

        void clearError() { write16(errP, 0); }

        bool write8(uint32_t address, uint8_t value) {
            return cpuMemOpExternal(cpu, &value, address, 1, true);
        }

        bool write16(uint32_t address, uint16_t value) {
            return cpuMemOpExternal(cpu, &value, address, 2, true);
        }

        bool write32(uint32_t address, uint32_t value) {
            return cpuMemOpExternal(cpu, &value, address, 4, true);
        }

        bool read8(uint32_t address, uint8_t& value) const {
            return cpuMemOpExternal(cpu, &value, address, 1, false);
        }

        bool read16(uint32_t address, uint16_t& value) const {
            return cpuMemOpExternal(cpu, &value, address, 2, false);
        }

        bool read32(uint32_t address, uint32_t& value) const {
            return cpuMemOpExternal(cpu, &value, address, 4, false);
        }

        bool writeBytes(uint32_t address, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i)
                if (!write8(address + i, bytes[i])) return false;
            return true;
        }

        bool writeString(uint32_t address, const char* value) {
            return writeBytes(address, value, strlen(value) + 1);
        }

        string readBytes(uint32_t address, size_t size) const {
            string value;
            for (size_t i = 0; i < size; ++i) {
                uint8_t byte = 0;
                if (!read8(address + i, byte)) break;
                value.push_back(static_cast<char>(byte));
            }
            return value;
        }

        SoC* soc;
        ArmCpu* cpu;
        uint32_t savedRegs[16];
        uint32_t sp, errP, addrP, bufP, lenP, nameP, dnsBufP, loopP;

       private:
        void restore() {
            for (unsigned i = 0; i < 16; ++i) cpuSetReg(cpu, i, savedRegs[i]);
            cpuClearSlowPath(cpu, SLOW_PATH_REASON_INJECTED_CALL_DONE);
        }
    };

    void CmdNetlibNativeTest(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);
        SoC* soc = ctx->soc;
        ArmCpu* cpu = soc->GetCpu();

        if (cpuIsModePace(cpu) || cpuIsThumb(cpu)) {
            cout << "netlib-native-test: CPU is not in ARM mode" << endl << flush;
            return;
        }

        const uint32_t entryOpen = netlibNativeEntryForTrap(0xa807);
        const uint32_t entryClose = netlibNativeEntryForTrap(0xa808);
        const uint32_t entryBind = netlibNativeEntryForTrap(0xa80b);
        const uint32_t entryOptionGet = netlibNativeEntryForTrap(0xa80a);
        const uint32_t entryConnect = netlibNativeEntryForTrap(0xa80c);
        const uint32_t entrySend = netlibNativeEntryForTrap(0xa811);
        const uint32_t entryReceive = netlibNativeEntryForTrap(0xa813);
        const uint32_t entryGetHostByName = netlibNativeEntryForTrap(0xa81b);
        if (!entryOpen || !entryClose || !entryBind || !entryOptionGet || !entryConnect ||
            !entrySend || !entryReceive || !entryGetHostByName) {
            cout << "netlib-native-test: native NetLib not discovered" << endl << flush;
            return;
        }

        NativeNetLibHarness h(soc);
        const uint32_t refNum = netlibGetRefNum();

        h.clearError();
        h.call(entryOpen, refNum, 2, 1, 0, 0, h.errP);
        const int16_t tcpHandle = h.result();
        cout << "native tcp socketOpen handle=" << tcpHandle << " err=" << h.error() << endl
             << flush;

        if (tcpHandle > 0) {
            h.write16(h.addrP, 2);
            h.write16(h.addrP + 2, 0x901f);      // htons(8080)
            h.write32(h.addrP + 4, 0x0100007f);  // inet_addr("127.0.0.1")

            h.clearError();
            h.call(entryConnect, refNum, static_cast<uint32_t>(tcpHandle), h.addrP, 8, 0,
                   h.errP);
            cout << "native tcp connect result=" << h.result() << " err=" << h.error() << endl
                 << flush;

            h.write16(h.bufP, 0);
            h.write16(h.lenP, 0);
            h.clearError();
            h.call(entryOptionGet, refNum, static_cast<uint32_t>(tcpHandle), 0xffff, 0x1007,
                   h.bufP, h.lenP, 0, h.errP);
            uint16_t socketError = 0, optionLength = 0;
            h.read16(h.bufP, socketError);
            h.read16(h.lenP, optionLength);
            cout << "native option-get result=" << h.result() << " err=" << h.error()
                 << " value=" << socketError << " len=" << optionLength << endl
                 << flush;

            h.writeString(h.bufP, "ping");
            h.clearError();
            h.call(entrySend, refNum, static_cast<uint32_t>(tcpHandle), h.bufP, 4, 0, 0, 0, 0,
                   h.errP);
            cout << "native tcp send result=" << h.result() << " err=" << h.error() << endl
                 << flush;

            this_thread::sleep_for(chrono::milliseconds(500));

            h.clearError();
            h.call(entryReceive, refNum, static_cast<uint32_t>(tcpHandle), h.bufP, 4, 0, 0, 0,
                   0, h.errP);
            const int16_t received = h.result();
            cout << "native tcp receive result=" << received << " err=" << h.error()
                 << " data=" << h.readBytes(h.bufP, received > 0 ? received : 0) << endl
                 << flush;

            h.clearError();
            h.call(entryClose, refNum, static_cast<uint32_t>(tcpHandle), 0, h.errP);
            cout << "native tcp socketClose result=" << h.result() << " err=" << h.error()
                 << endl
                 << flush;
        }

        h.clearError();
        h.call(entryOpen, refNum, 2, 2, 0, 0, h.errP);
        const int16_t udpHandle = h.result();
        cout << "native udp socketOpen handle=" << udpHandle << " err=" << h.error() << endl
             << flush;

        if (udpHandle > 0) {
            h.write16(h.addrP, 2);
            h.write16(h.addrP + 2, 0);
            h.write32(h.addrP + 4, 0);
            h.clearError();
            h.call(entryBind, refNum, static_cast<uint32_t>(udpHandle), h.addrP, 8, 0,
                   h.errP);
            cout << "native udp bind result=" << h.result() << " err=" << h.error() << endl
                 << flush;

            h.write16(h.addrP, 2);
            h.write16(h.addrP + 2, 0x911f);      // htons(8081)
            h.write32(h.addrP + 4, 0x0100007f);  // inet_addr("127.0.0.1")
            h.writeString(h.bufP, "ping");

            h.clearError();
            h.call(entrySend, refNum, static_cast<uint32_t>(udpHandle), h.bufP, 4, 0, h.addrP,
                   8, 0, h.errP);
            cout << "native udp send result=" << h.result() << " err=" << h.error() << endl
                 << flush;

            this_thread::sleep_for(chrono::milliseconds(500));

            h.write16(h.addrP, 0);
            h.write16(h.addrP + 2, 0);
            h.write32(h.addrP + 4, 0);
            h.write16(h.lenP, 8);
            h.clearError();
            h.call(entryReceive, refNum, static_cast<uint32_t>(udpHandle), h.bufP, 4, 0,
                   h.addrP, h.lenP, 0, h.errP);
            const int16_t udpReceived = h.result();
            uint16_t fromFamily = 0, fromPort = 0, fromLength = 0;
            uint32_t fromAddress = 0;
            h.read16(h.addrP, fromFamily);
            h.read16(h.addrP + 2, fromPort);
            h.read32(h.addrP + 4, fromAddress);
            h.read16(h.lenP, fromLength);
            cout << "native udp receive result=" << udpReceived << " err=" << h.error()
                 << " data=" << h.readBytes(h.bufP, udpReceived > 0 ? udpReceived : 0)
                 << " from=" << fromFamily << ":" << fromPort << " len=" << fromLength
                 << endl
                 << flush;

            h.clearError();
            h.call(entryClose, refNum, static_cast<uint32_t>(udpHandle), 0, h.errP);
            cout << "native udp socketClose result=" << h.result() << " err=" << h.error()
                 << endl
                 << flush;
        }

        h.writeString(h.nameP, "localhost");
        h.clearError();
        h.call(entryGetHostByName, refNum, h.nameP, h.dnsBufP, 0, h.errP);
        uint32_t dnsAddress = 0;
        h.read32(h.dnsBufP + 552, dnsAddress);
        cout << "native dns buffer=0x" << hex << h.rawResult() << " expected=0x" << h.dnsBufP
             << " err=" << dec << h.error() << " address=0x" << hex << dnsAddress << dec
             << endl
             << flush;
    }

    void CmdTap(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 2) return env.PrintUsage();

        int x, y;
        istringstream xStream(args[0]), yStream(args[1]);
        xStream >> x;
        yStream >> y;
        if (xStream.fail() || !xStream.eof() || yStream.fail() || !yStream.eof())
            return env.PrintUsage();

        if (x < 0 || x >= 320 || y < 0 || y >= 480) {
            cout << "tap coordinates out of bounds" << endl << flush;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        ctx->soc->PenDown(x, y);
        ctx->soc->PenUp();
        cout << "tap queued" << endl << flush;
    }

    void CmdStroke(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() < 4 || args.size() % 2 != 0) return env.PrintUsage();

        vector<pair<int, int>> points;
        for (size_t i = 0; i < args.size(); i += 2) {
            int x, y;
            istringstream sx(args[i]), sy(args[i + 1]);
            sx >> x;
            sy >> y;
            if (sx.fail() || sy.fail() || x < 0 || x >= 320 || y < 0 || y >= 480)
                return env.PrintUsage();
            points.emplace_back(x, y);
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        ctx->pendingPenPoints.push_back(points.front());
        for (size_t p = 1; p < points.size(); ++p)
            for (int i = 1; i <= 4; ++i)
                ctx->pendingPenPoints.emplace_back(
                    points[p - 1].first + (points[p].first - points[p - 1].first) * i / 4,
                    points[p - 1].second + (points[p].second - points[p - 1].second) * i / 4);
        cout << "stroke queued" << endl << flush;
    }

    void CmdTypeText(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        if (args[0].empty() || args[0].size() > 255) {
            cout << "text must be 1-255 ASCII characters" << endl << flush;
            return;
        }
        for (unsigned char c : args[0]) {
            if (c == 0 || c >= 0x80) {
                cout << "text must be 1-255 ASCII characters" << endl << flush;
                return;
            }
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        for (unsigned char c : args[0]) ctx->pendingKeys.push_back(c);
        cout << "text queued" << endl << flush;
    }

    void CmdKeyCode(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        int key;
        istringstream keyStream(args[0]);
        keyStream >> key;
        if (keyStream.fail() || !keyStream.eof() || key <= 0 || key > 0xffff) {
            cout << "key code must be between 1 and 65535" << endl << flush;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        ctx->pendingKeys.push_back(static_cast<uint16_t>(key));
        cout << "key queued" << endl << flush;
    }

    void CmdPressPower(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        // Keep the key down long enough for Palm OS keypad debounce.
        ctx->soc->JamKey(keyIdPower, 300);
        cout << "power button queued" << endl << flush;
    }

    void CmdDisplayStatus(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        cout << (ctx->soc->LcdEnabled() ? "display on" : "display off") << endl << flush;
    }

    void CmdScreenshot(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);
        cout << (ctx->renderer->SaveScreenshot(args[0].c_str()) ? "screenshot saved"
                                                                : "failed to save screenshot")
             << endl
             << flush;
    }

    void CmdAutomationStatus(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();
        const bool ready = systemStateIsUiInitialized(ctx->soc->GetSystemState()) &&
                           syscallDispatchM68kSupport(sd) && !syscallDispatchInProgress(sd) &&
                           ctx->pendingKeys.empty();
        cout << (ready ? "automation ready" : "automation busy") << endl << flush;
    }

    const vector<cli::Command> commandList(
        {{.name = "set-mips",
          .usage = "set-mips <mips>",
          .description = "Set target MIPS.",
          .cmd = CmdSetMips},
         {.name = "audio-on", .description = "Enable audio.", .cmd = CmdEnableAudio},
         {.name = "audio-off", .description = "Disable audio.", .cmd = CmdDisableAudio},
         {.name = "unmount", .description = "Unmount SD card.", .cmd = CmdUnmount},
         {.name = "mount",
          .usage = "mount <image>",
          .description = "Unmount SD card.",
          .cmd = CmdMount},
         {.name = "reset", .description = "Reset Pilot.", .cmd = CmdReset},
         {.name = "reset-no-ext",
          .description = "Reset Pilot w/o loading extensions.",
          .cmd = CmdResetNoExtensions},
         {.name = "reset-hard", .description = "Hard reset Pilot.", .cmd = CmdResetHard},
         {.name = "rotate", .description = "Rotate 90° CCW", .cmd = CmdRotate},
         {.name = "save-session",
          .usage = "save-session <session file> [card image]",
          .description = "Save session.",
          .cmd = CmdSaveSession},
         {.name = "save-sd",
          .usage = "save-sd <card image>",
          .description = "Save SD card.",
          .cmd = CmdSaveSd},
         {.name = "dump-mmu", .description = "Dump MMU mappings.", .cmd = CmdDumpMMU},
         {.name = "os-version", .description = "Retrieve OS version. ", .cmd = CmdOsVersion},
         {.name = "set-auto-off",
          .usage = "set-auto-off <seconds>",
          .description = "Set the Palm OS auto-off timeout in seconds.",
          .cmd = CmdSetAutoOff},
         {.name = "install",
          .usage = "install <database>",
          .description = "Install database.",
          .cmd = CmdInstall},
         {.name = "db-list", .description = "List databases.", .cmd = CmdDbList},
         {.name = "db-export-all",
          .usage = "db-export-all <file>",
          .description = "Export all databases.",
          .cmd = CmdDbExportAll},
         {.name = "db-export-rom",
          .usage = "db-export-rom <file>",
          .description = "Export RAM and ROM databases (excluding PACE cache).",
          .cmd = CmdDbExportRamRom},
         {.name = "db-export",
          .usage = "db-export <file>",
          .description = "Export all RAM databases (excluding PACE cache).",
          .cmd = CmdDbExportRam},
         {.name = "launch",
          .usage = "launch <name>",
          .description = "Launch app",
          .cmd = CmdLaunch},
         {.name = "netlib-native-test",
          .description = "Exercise ARM native NetLib entry points.",
          .cmd = CmdNetlibNativeTest},
         {.name = "tap",
          .usage = "tap <x> <y>",
          .description = "Tap native Palm screen or silkscreen coordinates.",
          .cmd = CmdTap},
         {.name = "stroke",
          .usage = "stroke <x0> <y0> <x1> <y1> [x2 y2 ...]",
          .description = "Queue a Palm pen stroke.",
          .cmd = CmdStroke},
         {.name = "type-text",
          .usage = "type-text <text>",
          .description = "Queue ASCII text as PalmOS keyboard input.",
          .cmd = CmdTypeText},
         {.name = "key-code",
          .usage = "key-code <1-65535>",
          .description = "Queue one PalmOS keyboard character code.",
          .cmd = CmdKeyCode},
         {.name = "press-power",
          .description = "Press and release the physical power button.",
          .cmd = CmdPressPower},
         {.name = "display-status",
          .description = "Report whether the LCD controller is enabled.",
          .cmd = CmdDisplayStatus},
         {.name = "screenshot",
          .usage = "screenshot <png_file>",
          .description = "Save the LCD as a native-resolution PNG.",
          .cmd = CmdScreenshot},
         {.name = "automation-status",
          .description = "Report whether command-driven PalmOS calls are ready.",
          .cmd = CmdAutomationStatus}});
}  // namespace

void commands::Register() { cli::AddCommands(commandList); }
void commands::ProcessPendingInput(Context& context) {
    if (!context.pendingPenPoints.empty()) {
        const auto point = context.pendingPenPoints.front();
        context.pendingPenPoints.pop_front();
        context.soc->PenDown(point.first, point.second);
        context.penGestureActive = true;
        return;
    }
    if (context.penGestureActive) {
        context.soc->PenUp();
        context.penGestureActive = false;
        return;
    }
    if (context.pendingKeys.empty() || context.soc->PenInputPending()) return;

    SyscallDispatch* sd = context.soc->GetSyscallDispatch();
    if (syscallDispatchEnqueueKey(sd, context.pendingKeys.front()))
        context.pendingKeys.pop_front();
}
