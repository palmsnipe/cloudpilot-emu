#include "rom_info5.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <string>

#include "device_type5.h"

#pragma GCC diagnostic ignored "-Wmultichar"

using namespace std;

namespace {
    constexpr uint32_t HAL_ID_DMITRY_TUNGSTEN_E3 = 'DmGR';
    constexpr uint32_t HAL_ID_TUNGSTEN_E2 = 'hspr';
    constexpr uint32_t HAL_ID_ZIRE72 = 'aZ72';
    constexpr uint32_t HAL_ID_PV = 'PvPv';
    constexpr uint32_t COMPANY_ID_PALM = 'Palm';

    constexpr uint32_t SIGNATURE = 0xfeedbeef;

    std::string formatMultichar(uint32_t multichar) {
        char str[5] = "????";

        for (int8_t i = 3; i >= 0; i--) {
            char c = multichar & 0xff;
            multichar >>= 8;

            if (c >= 0x21 && c <= 0x7e) str[i] = c;
        }

        return str;
    }

    const char* describeDeviceType(DeviceType5 deviceType) {
        switch (deviceType) {
            case DeviceType5::deviceTypePV:
                return "rePalm paravirtualized";

            case DeviceType5::deviceTypeE2:
                return "Tungsten E2";

            case DeviceType5::deviceTypeFrankenE2:
                return "Tungsten E3 / Dmitry's Frankenpilot";

            case deviceTypeZire72:
                return "Zire 72";

            case deviceTypeTX:
                return "Palm TX";

            default:
                return "unknown";
        }
    }
}  // namespace

RomInfo5::RomInfo5(const void* buffer, size_t size)
    : buffer(static_cast<const uint8_t*>(buffer)), size(size) {
    isValid = Parse();
}

bool RomInfo5::IsValid() const { return isValid; }

const char* RomInfo5::GetCardName() const { return cardName.c_str(); }

const char* RomInfo5::GetManufacturer() const { return manufacturer.c_str(); }

const char* RomInfo5::GetRomName() const { return romName.c_str(); }

bool RomInfo5::IsDmitryPatched() const {
    return (GetCardName() != string("PalmCard") || GetHalId() != HAL_ID_TUNGSTEN_E2 ||
            GetHalId() == HAL_ID_PV);
}

bool RomInfo5::NeedsNand() const { return isTxBootRom || !IsDmitryPatched(); }

bool RomInfo5::NeedsNandPatch() const { return !isTxBootRom && IsDmitryPatched(); }

bool RomInfo5::SupportsNand() const { return GetHalId() == HAL_ID_PV; }

uint32_t RomInfo5::GetCompanyId() const { return companyId; }

uint32_t RomInfo5::GetHalId() const { return halId; }

uint32_t RomInfo5::GetRecommendedRamSize() const {
    if (GetDeviceType() == deviceTypeZire72 || GetDeviceType() == deviceTypeTX) return 32ul << 20;

    return IsDmitryPatched() ? (32ul << 20) : (16ul << 20);
}

DeviceType5 RomInfo5::GetDeviceType() const {
    if (!isValid) return DeviceType5::deviceTypeInvalid;

    if (isTxBootRom) return deviceTypeTX;

    if (halId == HAL_ID_PV) {
        return DeviceType5::deviceTypePV;
    }

    if (companyId == COMPANY_ID_PALM && halId == HAL_ID_TUNGSTEN_E2) {
        return DeviceType5::deviceTypeE2;
    }

    if (companyId == COMPANY_ID_PALM && halId == HAL_ID_DMITRY_TUNGSTEN_E3) {
        return DeviceType5::deviceTypeFrankenE2;
    }

    if (companyId == COMPANY_ID_PALM && halId == HAL_ID_ZIRE72) return deviceTypeZire72;

    return DeviceType5::deviceTypeInvalid;
}

bool RomInfo5::Parse() {
    size_t offset = 0;
    bool signatureFound = false;
    bool error = false;

    for (offset = 0; offset + 12 <= size && !signatureFound && !error; offset += 32 * 1024) {
        uint32_t sig = Read32(offset + 8, error);
        signatureFound = sig == SIGNATURE;

        if (!signatureFound) continue;

        if (ParseAt(offset)) return true;
    }

    return ParseTxBootRom();
}

bool RomInfo5::ParseTxBootRom() {
    // TX NOR dumps begin with an ARM exception vector table rather than the
    // Palm card header used by the other OS 5 devices. Restrict detection to
    // the known dump size, vector layout and embedded Palm boot-ROM strings.
    if (!buffer || size != (16ul << 20)) return false;
    for (size_t offset = 0; offset < 32; offset += 4) {
        bool error = false;
        if (Read32(offset, error) != 0xe59ff018 || error) return false;
    }
    // Other Palm devices share the vector instructions but not these TX
    // vector targets; do not offer their unrecognized ROMs as Palm TX images.
    constexpr uint32_t vectorTargets[] = {0x60, 0x6c, 0x14, 0x6c, 0x6c, 0x54, 0x18, 0x1c};
    for (size_t i = 0; i < sizeof(vectorTargets) / sizeof(vectorTargets[0]); ++i) {
        bool error = false;
        if (Read32(32 + 4 * i, error) != vectorTargets[i] || error) return false;
    }

    const auto contains = [&](const char* marker) {
        const auto end = buffer + std::min<size_t>(size, 1ul << 20);
        return std::search(buffer, end, marker, marker + strlen(marker)) != end;
    };
    if (!contains("PalmCard") || !contains("palmOne Inc.")) return false;

    isTxBootRom = true;
    cardName = "Palm TX";
    manufacturer = "palmOne";
    romName = "Palm TX boot ROM";
    return true;
}

bool RomInfo5::ParseAt(size_t offset) {
    bool error = false;

    cardName = ReadString(offset + 0x10, 32, error);
    manufacturer = ReadString(offset + 0x30, 32, error);
    romName = ReadString(offset + 0x8c, 32, error);

    companyId = Read32(offset + 0x80, error);
    halId = Read32(offset + 0x84, error);

    return !error;
}

uint32_t RomInfo5::Read32(size_t offset, bool& error) const {
    if (error) return 0;

    if (offset + 4 > size) {
        error = true;
        return 0;
    }

    return static_cast<uint32_t>(buffer[offset]) | (static_cast<uint32_t>(buffer[offset + 1]) << 8) |
           (static_cast<uint32_t>(buffer[offset + 2]) << 16) |
           (static_cast<uint32_t>(buffer[offset + 3]) << 24);
}

std::string RomInfo5::ReadString(size_t offset, uint8_t maxLen, bool& error) const {
    if (error) return "";

    char str[256];
    bool terminated = false;

    for (size_t i = 0; i < maxLen && !terminated; i++) {
        str[i] = buffer[offset + i];
        terminated = str[i] == '\0';
    }

    if (!terminated) {
        error = true;
        return "";
    }

    return str;
}

std::ostream& operator<<(std::ostream& stream, RomInfo5& info) {
    if (!info.IsValid()) {
        stream << "invalid ROM" << std::endl;
        return stream;
    }

    stream << "device: " << describeDeviceType(info.GetDeviceType()) << std::endl
           << "card name: " << info.GetCardName() << std::endl
           << "ROM version: " << info.GetRomName() << std::endl
           << "manufacturer: " << info.GetManufacturer() << std::endl
           << "HAL ID: " << formatMultichar(info.GetHalId()) << std::endl
           << "company ID: " << formatMultichar(info.GetCompanyId()) << std::endl;

    return stream;
}
