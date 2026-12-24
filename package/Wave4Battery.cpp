// SPDX-License-Identifier: BSD-2-Clause-Patent
// CPH2551. All serial engines are dedicated to a single worker per bus.
// Keep gauge timing intact. The DP switch uses its own I2C hub engine.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/OSKextLib.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include "Wave4Policy.h"
#include "GeniI2c.h"

extern "C" {
volatile int32_t native_battery_stats[16], native_battery_raw[10];
bool sm8550_gcc_update32(volatile uint32_t *, uint32_t, uint32_t);
extern volatile uint32_t sheng_system_sleeping;
extern kmod_info_t g_kernel_kmod_info;
void wave4_battery_init(void) __asm__("__GLOBAL__sub_I_Wave4Battery.cpp");
int wave4_external_power(void);
}

namespace {
using wave4::Cell;
uint64_t safeUntil;
unsigned revisions[3];
struct Bus {
    IOMemoryMap *map;
    GeniI2c geni;
    uint32_t config;
};
Bus mainGauge, subGauge, fsa, amps;
int fsaResult;
uint32_t fsaRoot, fsaIrq;
IOMemoryMap *fsaPins;
static uint32_t rd(void *ctx, uint32_t offset) {
    return static_cast<volatile uint32_t *>(ctx)[offset / 4];
}
static void wr(void *ctx, uint32_t offset, uint32_t value) {
    static_cast<volatile uint32_t *>(ctx)[offset / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static IOMemoryMap *mapWindow(uint64_t pa, unsigned size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(pa, size);
    if (!mem) return nullptr;
    auto *m = mem->map(kIOMapAnywhere | kIOMapInhibitCache);
    mem->release();
    return m;
}
// Only the DP worker calls this, while holding its lock. Hub2 has a fixed
// source, unlike the DFS clocks of the general QUP wrappers.
int prepareFsa(const GeniIo &io) {
    void *ctx = io.ctx;
    if (((rd(ctx, GENI_FW_REVISION) >> 8) & 255u) != GENI_PROTO_I2C) return -5;
    if (rd(ctx, GENI_IF_DISABLE) & 1u) return -6;
    const bool cold = !(rd(ctx, GENI_CLK_CFG) & 1u) || !rd(ctx, GENI_SCL_COUNTERS);
    if (cold && !wave4::fsaXoClock(fsaRoot)) return -7;
    if (!fsaPins) fsaPins = mapWindow(0x0f114000, 0x2000); // TLMM 20/21
    if (!fsaPins) return -8;
    void *pins = reinterpret_cast<void *>(fsaPins->getVirtualAddress());
    for (unsigned i = 0; i < 2; ++i)
        if (!wave4::fsaPinAvailable(rd(pins, i * 0x1000))) return -9;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned offset = i * 0x1000;
        const uint32_t old = rd(pins, offset);
        if ((old & wave4::fsaPinMask) != wave4::fsaPinActive)
            wr(pins, offset, (old & ~wave4::fsaPinMask) | wave4::fsaPinActive);
        if ((rd(pins, offset) & wave4::fsaPinMask) != wave4::fsaPinActive) return -10;
    }
    if (cold) {
        // 100 kHz profile for 19.2 MHz. Do not reprogram an active SE.
        wr(ctx, 0x28, rd(ctx, 0x28) | 0x7fu);
        wr(ctx, 0xe30, rd(ctx, 0xe30) | 0xfu);
        wr(ctx, 0x24, 0x7fu);
        wr(ctx, 0x20, 1u);
        wr(ctx, 0xe18, 0);
        wr(ctx, GENI_CLK_CFG, (7u << 4) | 1u);
        wr(ctx, GENI_SCL_COUNTERS, (10u << 20) | (12u << 10) | 26u);
    }
    return 0;
}
bool prepare(Bus &b, uint64_t pa, uint32_t vote, uint32_t mask, uint32_t halt) {
    IOMemoryMap *gcc = mapWindow(0x100000, 0x54000);
    if (!gcc) return false;
    auto *regs = reinterpret_cast<volatile uint32_t *>(gcc->getVirtualAddress());
    bool ok = sm8550_gcc_update32(regs + vote/4, 0, mask);
    for (unsigned n = 0; ok && n < 200 && (regs[halt/4] >> 31); ++n) IODelay(10);
    ok = ok && !(regs[halt/4] >> 31);
    if (ok && &b == &fsa) fsaRoot = regs[0x17044 / 4];
    gcc->release();
    if (!ok) return false;
    if (!b.map) b.map = mapWindow(pa, 0x4000);
    if (!b.map) return false;
    GeniIo io = {rd, wr, reinterpret_cast<void *>(b.map->getVirtualAddress())};
    if (rd(io.ctx, GENI_STATUS) & GENI_M_CMD_ACTIVE) {
        if (&b == &fsa) fsaResult = -4;
        return false;
    }
    if (&b == &fsa) {
        b.config = (((rd(io.ctx, GENI_FW_REVISION) >> 8) & 255u) << 24) | (rd(io.ctx, GENI_CLK_CFG) & 0xffffffu);
        fsaResult = prepareFsa(io);
        if (fsaResult) return false;
        fsaResult = -11;
    }
    if (geni_i2c_prepare(&b.geni, &io, 0, &b.config)) return false;
    // Polling only, don't deliver a serial-engine IRQ without a handler.
    wr(io.ctx, GENI_SE_IRQ_EN, rd(io.ctx, GENI_SE_IRQ_EN) & ~GENI_SE_M_IRQ_EN);
    return true;
}
bool xfer(Bus &b, uint8_t addr, uint8_t reg, unsigned width, unsigned &value) {
    auto &g = b.geni;
    g.address = addr;
    if (width ? geni_i2c_start_read_bytes(&g, &reg, 1, width) :
                geni_i2c_start_write(&g, reg, (uint8_t)value)) return false;
    int rc = GeniPending;
    for (int phase = 0; rc == GeniPending && phase < 3; ++phase) {
        for (int i = 0; i < 400 && (rc = geni_i2c_poll(&g)) == GeniPending; ++i) IODelay(5);
        if (rc == GeniPending) rc = geni_i2c_timeout(&g);
    }
    if (rc != GeniDone) return false;
    if (width) value = g.rx & (width == 2 ? 0xffffu : 0xffu);
    return true;
}
bool sample(Bus &b, Cell &c) {
    unsigned raw = 0;
    if (!xfer(b, 0x55, 0x2c, 2, c.soc) || !xfer(b, 0x55, 0x08, 2, c.mv) ||
        !xfer(b, 0x55, 0x06, 2, c.deciKelvin) || !xfer(b, 0x55, 0x14, 2, raw)) return false;
    c.ma = (int16_t)raw;
    return c.valid();
}
void probeAmps() {
    if (!prepare(amps, 0xa98000, 0x52008, (15u << 18) | (1u << 28), 0x18754)) return;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned v = 0;
        if (xfer(amps, 0x34 + i, 0x03, 2, v) && v && v != 0xffff)
            __atomic_store_n(&revisions[i], ((v & 255) << 8) | (v >> 8), __ATOMIC_RELEASE);
    }
}
}

extern "C" bool wave4_source_safe(void) {
    return !sheng_system_sleeping && mach_absolute_time() < __atomic_load_n(&safeUntil, __ATOMIC_ACQUIRE);
}
extern "C" int sheng_i2c_hub2_xfer(uint8_t addr, uint8_t reg, uint8_t *val, int write) {
    if (!val || addr != 0x42 || (write && reg != 4 && reg != 5)) return -1;
    fsaResult = -2;
    if (!prepare(fsa, 0x988000, 0x52008, (3u << 7) | (1u << 12), 0x1703c)) return fsaResult;
    unsigned v = write ? *val : 0;
    if (!xfer(fsa, addr, reg, write ? 0 : 1, v)) {
        fsaIrq = fsa.geni.error_status;
        fsaResult = -20 - (int)fsa.geni.error;
        geni_i2c_recover(&fsa.geni, [](unsigned us) { IODelay(us); });
        // Recovery re-enables the master IRQ for interrupt-driven clients.
        void *ctx = fsa.geni.io.ctx;
        wr(ctx, GENI_SE_IRQ_EN, rd(ctx, GENI_SE_IRQ_EN) & ~GENI_SE_M_IRQ_EN);
        return fsaResult;
    }
    if (!write) *val = (uint8_t)v;
    fsaResult = 0;
    return 0;
}
// Called under the DP worker's lock, never accesses MMIO from the logger.
extern "C" void xueying_fsa_report(char *out, size_t n) {
    snprintf(out, n, " i2c=%d cfg=%x root=%x irq=%x", fsaResult, fsa.config, fsaRoot, fsaIrq);
}
extern "C" void wave4_amp_report(char *out, size_t n) {
    snprintf(out, n, "[amps] TFA9873 REV 34=%x 35=%x 36=%x (read only)",
             __atomic_load_n(&revisions[0], __ATOMIC_ACQUIRE),
             __atomic_load_n(&revisions[1], __ATOMIC_ACQUIRE),
             __atomic_load_n(&revisions[2], __ATOMIC_ACQUIRE));
}

class XueyingBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(XueyingBattery)
public:
    static void run(void *ctx, wait_result_t) {
        auto *self = static_cast<XueyingBattery *>(ctx);
        bool published = false;
        unsigned probe = 1;
        PE_parse_boot_argn("amps", &probe, sizeof probe);
        if (probe) probeAmps();
        for (;;) {
            if (sheng_system_sleeping) {IOSleep(1000); continue;}
            Cell a = {}, b = {};
            const bool first = prepare(mainGauge, 0x880000, 0x52010, 0x1f, 0x1e004) && sample(mainGauge, a);
            const bool second = prepare(subGauge, 0x98c000, 0x52008, (3u << 7) | (1u << 13), 0x17058) && sample(subGauge, b);
            native_battery_raw[1] = first ? (int)a.soc : -1;
            native_battery_raw[2] = a.mv;
            native_battery_raw[3] = second ? (int)b.soc : -1;
            native_battery_raw[4] = b.mv;
            native_battery_raw[7] = first | (second << 1);
            uint64_t deadline = 0;
            if (first && second && a.canSource() && b.canSource())
                clock_interval_to_deadline(12, 1000000000, &deadline);
            __atomic_store_n(&safeUntil, deadline, __ATOMIC_RELEASE);
            if (first && second) {
                unsigned soc = wave4::weighted(a.soc, b.soc), mv = wave4::weighted(a.mv, b.mv);
                int ma = a.ma + b.ma, temp = (int)(a.deciKelvin > b.deciKelvin ? a.deciKelvin : b.deciKelvin) - 2731;
                int ext = wave4_external_power();
                native_battery_stats[0] = 4;
                native_battery_stats[5] = 1 | ((ext == 1) << 1) | ((ext == 1 && ma > 0) << 2);
                native_battery_raw[0] = soc;
                native_battery_stats[1] = soc;
                native_battery_stats[2] = mv;
                native_battery_raw[6] = ma;
                native_battery_stats[3] = ma;
                native_battery_raw[5] = temp;
                native_battery_stats[4] = temp;
                self->setBatteryInstalled(true);
                self->setMaxCapacity(100);
                self->setCurrentCapacity(soc);
                self->setVoltage(mv);
                self->setAmperage(ma);
                if (ext >= 0) self->setExternalConnected(ext == 1);
                self->setIsCharging(ext == 1 && ma > 0);
                self->setAtWarnLevel(soc <= 15);
                self->setAtCriticalLevel(soc <= 5);
                self->setProperty("GaugeDataValid", kOSBooleanTrue);
                self->updateStatus();
                if (!published) {self->registerService(); published = true;}
            } else {
                native_battery_stats[0] = -2;
                if (published) self->setProperty("GaugeDataValid", kOSBooleanFalse);
            }
            IOSleep(5000);
        }
    }
};
OSDefineMetaClassAndStructors(XueyingBattery, IOPMPowerSource)

extern "C" void xueying_sensors_start(void) {
    unsigned enabled = 1;
    PE_parse_boot_argn("battery", &enabled, sizeof enabled);
    if (!enabled || native_battery_stats[0]) return;
    native_battery_stats[0] = -10;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    wave4_battery_init();
    if (OSMetaClass::postModLoad(handle)) return;
    XueyingBattery *b = OSTypeAlloc(XueyingBattery);
    IOService *platform = IOService::getPlatform();
    if (!b || !b->init() || !b->attach(platform)) {OSSafeReleaseNULL(b); return;}
    thread_t thread = nullptr;
    native_battery_stats[0] = 1;
    if (kernel_thread_start(XueyingBattery::run, b, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else {native_battery_stats[0] = -11; b->detach(platform);}
    b->release();
}
