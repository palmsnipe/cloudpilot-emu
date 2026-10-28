#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>

#include "../../src/uarm/uarm/pxa_TIMR.cpp"
#include "../../src/uarm/uarm/pxa270_UDC.cpp"

void pxaIcInt(PxaIc*, uint_fast8_t, bool) {}
void pxaGpioTimerOutputsChanged(PxaGpio*) {}
bool memRegionAdd(ArmMem*, uint32_t, uint32_t, ArmMemAccessF, void*) { return true; }
extern "C" void uarmAbort() { std::abort(); }

static constexpr uint32_t BASE = 0x40a00000;
static void wr(PxaTimr* timer, uint32_t offset, uint32_t value) {
    if (!pxaTimrPrvMemAccessF(timer, BASE + offset, 4, true, &value)) std::abort();
}
static uint32_t rd(PxaTimr* timer, uint32_t offset) {
    uint32_t value = 0;
    if (!pxaTimrPrvMemAccessF(timer, BASE + offset, 4, false, &value)) std::abort();
    return value;
}
static PxaTimr* fresh() { return pxaTimrInit(nullptr, nullptr, true); }

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "watchdog") == 0) {
        auto* t = fresh();
        wr(t, 0x0c, 1);  // OSMR3
        wr(t, 0x18, 1);  // OWER.WME
        pxaTimrTick(t, 1);
        std::puts("watchdog returned");
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "usb") == 0) {
        auto* udc = pxa270UdcInit(nullptr, nullptr, nullptr);
        uint32_t value = 0;
        pxa270UdcPrvMemAccessF(udc, 0x40600300, 4, false, &value);
        std::puts("usb fifo returned");
        return 0;
    }
    {
        auto* t = fresh();
        wr(t, 0x00, 5); wr(t, 0x1c, 1); wr(t, 0x10, 0);
        pxaTimrTick(t, 4);
        auto before = rd(t, 0x14);
        pxaTimrTick(t, 1);
        auto at = rd(t, 0x14);
        std::printf("base timer: status before match=%#x, at match=%#x (expected 0, 1)\n", before, at);
    }
    {
        auto* t = fresh();
        wr(t, 0x00, 7); wr(t, 0x1c, 1); wr(t, 0x10, 7);
        std::printf("OSCR0 write equals OSMR0: status=%#x (expected bit 0 set immediately)\n", rd(t, 0x14));
    }
    {
        auto* t = fresh();
        wr(t, 0x80, 5); wr(t, 0xc0, 0x84); wr(t, 0x40, 0); wr(t, 0x1c, 1 << 4);
        pxaTimrTick(t, 37);
        std::printf("channel 4 one-shot: OSCR4=%u, status=%#x (expected counter 5 and bit 4 set)\n", rd(t, 0x40), rd(t, 0x14));
    }
    {
        auto* t = fresh();
        wr(t, 0x90, 100); wr(t, 0xd0, 0xc4); wr(t, 0x50, 0);
        wr(t, 0x98, 5); wr(t, 0xd8, 0); wr(t, 0x1c, 1 << 10);
        pxaTimrTick(t, 19);
        std::printf("channel 10 sharing OSCR8: OSCR8=%u, status=%#x (expected bit 10 set at counter 5)\n", rd(t, 0x50), rd(t, 0x14));
    }
    {
        auto* t = fresh();
        wr(t, 0x80, 5); wr(t, 0xc0, 0xcc); wr(t, 0x40, 0); wr(t, 0x1c, 1 << 4);
        pxaTimrTick(t, 100);
        std::printf("channel 4 periodic reset, batched 100 ticks: OSCR4=%u (expected 0 after 30 one-MHz increments)\n", rd(t, 0x40));
    }
}
