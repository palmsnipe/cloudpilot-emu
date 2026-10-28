//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include <stdlib.h>
#include <string.h>

#include "ac97dev_WM9712L.h"
#include "cputil.h"
#include "device.h"
#include "device_type5.h"
#include "palm_pxa_touch.h"
#include "memory_buffer.h"
#include "mmiodev_DirectNAND.h"
#include "pxa270_KPC.h"
#include "RAM.h"
#include "savestate/savestateAll.h"
#include "uartdev_bcm2035.h"

// clang-format off
/*
		GPIO	DIR	VAL	AFR	EDGE	NOTES
		0		IN		0
		1		IN		1			gpio reset
		2		IN		0
		3		IN		0
		4		IN		0	FE 		checked in FIQ handler of all places.... if high, ignored. probbly cradle detect (low if cradled)
		5		IN		0
		6		OUT	LO	1			MMC clock
		7		IN		0
		8		OUT	LO	1			MMC CS0
		9		IN		0
		10		IN		0			sd card detect (Active low)
		11		IN		0
		12		IN		0	RE FE 	headphone detect?		[GUESS]
		13		IN		0
		14		IN		0
		15		OUT	LO	2			nCS1
		16		OUT	LO	2			PWM0
		17		OUT	HI	0
		18		OUT	LO	0
		19		IN		0
		20		IN		0
		21		IN		0
		22		IN		0
		23		OUT	LO	0
		24		OUT	LO	0
		25		IN		0
		26		OUT	HI	0			WM9712L power? enabled when enabling pen. hi for power
		27		OUT	LO	0
		28		IN		1			AC97 bit_clk
		29		IN		1			AC97 Sdata_in0
		30		OUT	LO	2			AC97 Sdata_out
		31		OUT	LO	2			AC97 sync
		32		OUT	HI	0
		33		OUT	LO	0
		34		IN		1			FFUART RX
		35		IN		0
		36		OUT	LO	0
		37		OUT	HI	0
		38		OUT	LO	0
		39		OUT	LO	2			FFUART TX
		40		IN		0	FE 		hotsync button?		[GUESS]
		41		OUT	LO	0
		42		IN		3			HWUART RX
		43		OUT	LO	3			HWUART TX
		44		IN		3			HWUART CTS
		45		OUT	LO	3			HWUART RTS
		46		IN		2			STUART RX
		47		OUT	LO	1			STUART TX
		48		OUT	LO	0
		49		IN		0
		50		IN		0	RE 		probably pen detect
		51		IN		0			card write protect switch (active high)
		52		IN		0			low on boot causes manufacturing test to be entered
		53		IN		0
		54		OUT	LO	0
		55		OUT	LO	0			SD power (active high)
		56		OUT	HI	0
		57		OUT	HI	0
		58		OUT	LO	2			LDD[0]
		59		OUT	LO	2			LDD[1]
		60		OUT	LO	2			LDD[2]
		61		OUT	LO	2			LDD[3]
		62		OUT	LO	2			LDD[4]
		63		OUT	LO	2			LDD[5]
		64		OUT	LO	2			LDD[6]
		65		OUT	LO	2			LDD[7]
		66		OUT	LO	2			LDD[8]
		67		OUT	LO	2			LDD[9]
		68		OUT	LO	2			LDD[10]
		69		OUT	LO	2			LDD[11]
		70		OUT	LO	2			LDD[12]
		71		OUT	LO	2			LDD[13]
		72		OUT	LO	2			LDD[14]
		73		OUT	LO	2			LDD[15]
		74		OUT	LO	2			LCD FCLK
		75		OUT	LO	2			LCD LCLK
		76		OUT	LO	2			LCD PCLK
		77		OUT	LO	2			LCD AC BIAS
		78		OUT	LO	0
		79		IN		0			NAND nRDY
		80		OUT	LO	0
		81		OUT	LO	0
		82		OUT	LO	0
		83		OUT	LO	0
		84		OUT	LO	0
		85		IN		0
*/
// clang-format on

struct Device {
    struct WM9712L *wm9712L;
    struct DirectNAND *nand;
    struct Bcm2035 *bcm2035;
    struct PxaGpio *gpio;
    struct ArmRam *weirdBusAccess;
    struct MemoryBuffer weirdBusBuffer;
    struct PxaKpc *kpc;
    uint32_t txNoRamMarker;

    struct Reschedule reschedule;

    enum DeviceType5 type;
};

#define TX_NO_RAM_MARKER_BASE 0xA5FFFFFCUL

static bool devicePrvTxNoRamMarkerAccess(void *ctx, uint32_t pa, uint_fast8_t size, bool write,
                                         void *buf) {
    struct Device *dev = static_cast<struct Device *>(ctx);

    if (size != 4 || pa != TX_NO_RAM_MARKER_BASE) return false;

    if (write)
        dev->txNoRamMarker = *static_cast<uint32_t *>(buf);
    else
        *static_cast<uint32_t *>(buf) = ~dev->txNoRamMarker;

    return true;
}

uint32_t deviceGetDefaultRamSize(enum DeviceType5 type) {
    return type == deviceTypeZire72 || type == deviceTypeTX ? (32UL << 20) : (16UL << 20);
}

bool deviceSupportsRamSize(uint32_t size) { return size == (16ul << 20) || size == (32ul << 20); }

enum RamTermination deviceGetRamTerminationStyle(void) { return RamTerminationMirror; }

enum RamTermination deviceGetRamTerminationStyle(enum DeviceType5 type) {
    return RamTerminationMirror;
}

uint_fast8_t deviceGetSocRev(void) { return 0; }

uint_fast8_t deviceGetSocRev(enum DeviceType5 type) {
    return type == deviceTypeZire72 || type == deviceTypeTX ? 2 : 0;
}

bool deviceNeedsNand(enum DeviceType5 type) { return type != deviceTypeZire72; }

size_t deviceGetNandSize(enum DeviceType5 type) {
    if (type == deviceTypeTX) return 2112UL * 64 * 1024;

    return deviceNeedsNand(type) ? 34603008 : 0;
}

static void devicePrvReschedule(void *ctx, uint32_t task) {
    struct Device *dev = (struct Device *)ctx;

    if (task == RESCHEDULE_TASK_NAND)
        dev->reschedule.rescheduleCb(dev->reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
}

struct Device *deviceSetup(enum DeviceType5 type, struct SocPeriphs *sp,
                           struct Reschedule reschedule, struct GetEmuTime getTime,
                           struct Keypad *kp, struct VSD *vsd, uint8_t *nandContent,
                           size_t nandSize, const struct MemoryBuffer *pageBuffer) {
    static const struct NandSpecs e2NandSpecs = {
        .bytesPerPage = 528,
        .blocksPerDevice = 2048,
        .pagesPerBlockLg2 = 5,
        .flags = NAND_FLAG_SAMSUNG_ADDRESSED_VIA_AREAS,
        .devIdLen = 2,
        .devId = {0xec, 0x75},
    };
    static const struct NandSpecs txNandSpecs = {
        .bytesPerPage = 2112,
        .blocksPerDevice = 1024,
        .pagesPerBlockLg2 = 6,
        .flags = NAND_HAS_SECOND_READ_CMD,
        .devIdLen = 5,
        .devId = {0xec, 0xf1, 0x00, 0x95, 0x40},
    };

    struct Device *dev;

    dev = (struct Device *)malloc(sizeof(*dev));
    if (!dev) ERR("cannot alloc device");

    dev->type = type;

    dev->gpio = sp->gpio;
    dev->kpc = type == deviceTypeTX ? static_cast<struct PxaKpc *>(sp->kpc) : nullptr;
    dev->nand = nullptr;
    dev->weirdBusAccess = nullptr;
    dev->txNoRamMarker = 0;
    memset(&dev->weirdBusBuffer, 0, sizeof(dev->weirdBusBuffer));

    struct Reschedule deviceReschedule = {.rescheduleCb = devicePrvReschedule, .ctx = dev};

    dev->reschedule = reschedule;

    const int8_t wm9712IrqPin =
        type == deviceTypeZire72 || type == deviceTypeTX ? 27 : 50;
    dev->wm9712L = wm9712LInit(sp->ac97, sp->gpio, wm9712IrqPin);
    if (!dev->wm9712L) ERR("Cannot init WM9712L");

    dev->bcm2035 =
        type == deviceTypeZire72 || type == deviceTypeTX ? nullptr : bcm2035Init(getTime);

    if (type == deviceTypeZire72) {
        if (!memoryBufferAllocate(&dev->weirdBusBuffer, MEMORY_BUFFER_GRANULARITY))
            ERR("Cannot allocate Zire 72 cache-clean buffer");

        dev->weirdBusAccess =
            ramInit(sp->mem, sp->soc, 0x04090000UL, 0x40, &dev->weirdBusBuffer, false);
        if (!dev->weirdBusAccess) ERR("Cannot init Zire 72 cache-clean mapping");
    } else if (type == deviceTypeTX) {
        dev->nand = directNandInit(sp->mem, deviceReschedule, 0x06000000UL, 0x05000000UL,
                                   0x04000000UL, 0x00ffffffUL, sp->gpio, 18, &txNandSpecs,
                                   nandContent, nandSize, pageBuffer);
        if (!dev->nand) ERR("Cannot init Palm TX NAND");

        if (!memRegionAdd(sp->mem, TX_NO_RAM_MARKER_BASE, 4, devicePrvTxNoRamMarkerAccess, dev))
            ERR("Cannot init Palm TX no-RAM marker");
    } else {
        dev->nand =
            directNandInit(sp->mem, deviceReschedule, 0x04000002UL, 0x04000004UL, 0x04000000UL,
                           0x00fffff9ul, sp->gpio, 79, &e2NandSpecs, nandContent, nandSize,
                           pageBuffer);
        if (!dev->nand) ERR("Cannot init NAND");
    }

    if (type == deviceTypeZire72) {
        if (!keypadAddGpioKey(kp, keyIdPower, 0, false)) ERR("Cannot init power key\n");

        pxaGpioSetState(sp->gpio, 1, true);   // reset button
        pxaGpioSetState(sp->gpio, 14, true);  // no SD card
        pxaGpioSetState(sp->gpio, 37, true);  // no manufacturing test rig

        wm9712LsetAuxVoltage(dev->wm9712L, WM9712LauxPinBmon, 4200 / 3);
        sp->nand = nullptr;
        return dev;
    }

    if (type == deviceTypeTX) {
        if (!keypadAddGpioKey(kp, keyIdPower, 0, false)) ERR("Cannot init power key\n");

        pxaGpioSetState(sp->gpio, 0, true);   // battery high
        pxaGpioSetState(sp->gpio, 1, true);   // reset button
        pxaGpioSetState(sp->gpio, 10, true);  // no HotSync button
        pxaGpioSetState(sp->gpio, 12, true);  // external power connected
        pxaGpioSetState(sp->gpio, 14, true);  // no SD card
        pxaGpioSetState(sp->gpio, 37, true);  // no manufacturing test rig
        pxaGpioSetState(sp->gpio, 90, true);  // no USB cable

        wm9712LsetAuxVoltage(dev->wm9712L, WM9712LauxPinBmon, 4200 / 3);
        sp->nand = directNandGetNand(dev->nand);
        return dev;
    }

    if (!keypadAddGpioKey(kp, keyIdHard1, 11, false)) ERR("Cannot init hardkey1 (datebook)\n");

    if (!keypadAddGpioKey(kp, keyIdHard2, 13, false)) ERR("Cannot init hardkey2 (address)\n");

    if (!keypadAddGpioKey(kp, keyIdHard3, 7, false)) ERR("Cannot init hardkey3 (ToDo)\n");

    if (!keypadAddGpioKey(kp, keyIdHard4, 5, false)) ERR("Cannot init hardkey4 (Memos)\n");

    if (!keypadAddGpioKey(kp, keyIdDown, 21, false)) ERR("Cannot init down key\n");

    if (!keypadAddGpioKey(kp, keyIdUp, 22, false)) ERR("Cannot init up key\n");

    if (!keypadAddGpioKey(kp, keyIdLeft, 19, false)) ERR("Cannot init left key\n");

    if (!keypadAddGpioKey(kp, keyIdRight, 20, false)) ERR("Cannot init right key\n");

    if (!keypadAddGpioKey(kp, keyIdSelect, 14, false)) ERR("Cannot init select key\n");

    if (!keypadAddGpioKey(kp, keyIdPower, 2, false))  // XXX: change this to tru eot boot with
                                                      // poewr key inverted. press ESC to release.
        ERR("Cannot init power key\n");

    sp->gpio = sp->gpio;

    pxaGpioSetState(sp->gpio, 1, true);  // reset button

    pxaGpioSetState(sp->gpio, 4,
                    true);  // not in cradle (also prevents FIQ wtchdog from firing after 5 sec)

    pxaGpioSetState(sp->gpio, 40, true);  // no hotsync button pressed [??]

    pxaGpioSetState(sp->gpio, 12, false);  // no headphones [??]

    pxaGpioSetState(sp->gpio, 52, true);  // no manufacturing test mode please

    wm9712LsetAuxVoltage(dev->wm9712L, WM9712LauxPinBmon, 4200 / 3);  // main battery is 4.2V

    deviceSetSdCardInserted(dev, false);

    if (dev->bcm2035) {
        // yes, this is really swapped
        sp->dbgUart = sp->uarts[3];  // BTUART
        sp->btUart = sp->uarts[1];   // HWUART
        bcm2035RegisterWithUart(dev->bcm2035, sp->btUart);
    } else {
        sp->dbgUart = sp->uarts[1];  // HWUART
    }

    sp->nand = directNandGetNand(dev->nand);

    return dev;
}

void devicePeriodic(struct Device *dev, uint32_t tier) {
    if (tier == DEVICE_PERIODIC_TIER0 && dev->nand) directNandPeriodic(dev->nand);
}

void devicePcmPeriodic(struct Device *dev) { wm9712Lperiodic(dev->wm9712L); }

void devicePlaySystemSound(struct Device *dev, uint16_t soundId, uint16_t volume) {
    wm9712LplaySystemSound(dev->wm9712L, soundId, volume);
}

bool devicePlaySystemWave(struct Device *dev, uint16_t soundId, uint16_t volume,
                          const int16_t *samples, uint32_t sampleCount, uint32_t sampleRate,
                          uint16_t channels) {
    return wm9712LplaySystemWave(dev->wm9712L, soundId, volume, samples, sampleCount, sampleRate,
                                 channels);
}

void deviceStopSystemSound(struct Device *dev) { wm9712LstopSystemSound(dev->wm9712L); }

void devicePlaySimpleSound(struct Device *dev, uint32_t frequency, uint16_t amplitude,
                           int32_t durationMs) {
    wm9712LplaySimpleSound(dev->wm9712L, frequency, amplitude, durationMs);
}

void deviceStopSimpleSound(struct Device *dev) { wm9712LstopSimpleSound(dev->wm9712L); }

void deviceTouch(struct Device *dev, int x, int y) {
    if (dev->type == deviceTypeZire72 || dev->type == deviceTypeTX) {
        wm9712LsetPen(dev->wm9712L, x >= 0 ? palmPxaTouchAdcX(x) : -1,
                      y >= 0 ? palmPxaTouchAdcY(dev->type, y) : -1, 100);
    } else {
        wm9712LsetPen(dev->wm9712L, (x >= 0 && y >= 0) ? 280 + 10 * x : -1,
                      (x >= 0 && y >= 0) ? 210 + 7 * y : -1, 1000);
    }
}

void deviceKey(struct Device *dev, uint32_t key, bool down) {
    if (dev->type != deviceTypeTX) return;

    static const enum KeyId map[3][4] = {
        {keyIdPower, keyIdHard2, keyIdUp, keyIdRight},
        {keyIdHard1, keyIdHard3, keyInvalid, keyInvalid},
        {keyIdSelect, keyIdHard4, keyIdDown, keyIdLeft},
    };

    for (uint_fast8_t col = 0; col < 3; col++) {
        for (uint_fast8_t row = 0; row < 4; row++) {
            if (map[col][row] == key) {
                pxaKpcMatrixKeyChange(dev->kpc, row, col, down);
                return;
            }
        }
    }
}


bool deviceTaskRequired(struct Device *dev, uint32_t tier) {
    if (tier == DEVICE_PERIODIC_TIER0) {
        return dev->nand && directNandTaskRequired(dev->nand);
    } else {
        return true;
    }
}

void deviceSetAudioQueue(struct Device *dev, struct AudioQueue *audioQueue) {
    wm9712LsetAudioQueue(dev->wm9712L, audioQueue);
}

void deviceSetMicQueue(struct Device *dev, struct AudioQueue *micQueue) {
    wm9712LsetMicQueue(dev->wm9712L, micQueue);
}

bool deviceI2sConnected() { return false; }

void deviceSetSdCardInserted(struct Device *dev, bool inserted) {
    pxaGpioSetState(dev->gpio,
                    dev->type == deviceTypeZire72 || dev->type == deviceTypeTX ? 14 : 10,
                    !inserted);
}

enum DeviceType5 deviceGetType(struct Device *dev) { return dev->type; }

template <typename T>
void deviceSave(struct Device *dev, T &savestate) {
    wm9712Lsave(dev->wm9712L, savestate);
    if (dev->nand) directNandSave(dev->nand, savestate);
    if (dev->bcm2035) bcm2035Save(dev->bcm2035, savestate);
}

template <typename T>
void deviceLoad(struct Device *dev, T &loader) {
    wm9712Load(dev->wm9712L, loader);
    if (dev->nand) directNandLoad(dev->nand, loader);
    if (dev->bcm2035) bcm2035Load(dev->bcm2035, loader);
}

template void deviceSave<Savestate<ChunkType>>(Device *dev, Savestate<ChunkType> &savestate);
template void deviceSave<SavestateProbe<ChunkType>>(Device *dev,
                                                    SavestateProbe<ChunkType> &savestate);
template void deviceLoad<SavestateLoader<ChunkType>>(Device *dev,
                                                     SavestateLoader<ChunkType> &loader);
