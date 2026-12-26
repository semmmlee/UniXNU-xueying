// SPDX-License-Identifier: BSD-2-Clause-Patent
// CPH2551. All serial engines are dedicated to a single worker per bus.
// Keep gauge timing intact. The DP switch uses its own I2C hub engine.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/OSKextLib.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include "ShengPowerPolicy.h"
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
static void recoverBus(Bus &b) {
    if (!b.map) return;
    void *ctx = reinterpret_cast<void *>(b.map->getVirtualAddress());
    b.geni.io = {rd, wr, ctx};
    geni_i2c_recover(&b.geni, [](unsigned us) { IODelay(us); });
    // Recovery re-enables the master IRQ for interrupt-driven clients.
    wr(ctx, GENI_SE_IRQ_EN, rd(ctx, GENI_SE_IRQ_EN) & ~GENI_SE_M_IRQ_EN);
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
        if (&b == &fsa) {
            fsaResult = -4;
            return false;
        }
        recoverBus(b);
        if (rd(io.ctx, GENI_STATUS) & GENI_M_CMD_ACTIVE) return false;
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
        for (int i = 0; i < 1200 && (rc = geni_i2c_poll(&g)) == GeniPending; ++i) IODelay(5);
        if (rc == GeniPending) rc = geni_i2c_timeout(&g);
    }
    if (rc != GeniDone) {
        if (&b != &fsa) recoverBus(b);
        return false;
    }
    if (width) value = g.rx & (width == 2 ? 0xffffu : 0xffu);
    return true;
}
bool sample(Bus &b, Cell &c) {
    unsigned raw = 0;
    if (!xfer(b, 0x55, 0x2c, 2, c.soc) || !xfer(b, 0x55, 0x08, 2, c.mv) ||
        !xfer(b, 0x55, 0x06, 2, c.deciKelvin) || !xfer(b, 0x55, 0x14, 2, raw)) return false;
    c.ma = (int16_t)raw;
    if (!c.valid()) return false;
    unsigned rem = 0, full = 0;
    if (xfer(b, 0x55, 0x10, 2, rem) && xfer(b, 0x55, 0x12, 2, full)) {
        c.remMah = rem;
        c.fullMah = full;
    } else {
        c.remMah = 0;
        c.fullMah = 0;
    }
    return true;
}
bool sampleGauge(Bus &b, uint64_t pa, uint32_t vote, uint32_t mask, uint32_t halt, Cell &c) {
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        c = {};
        if (prepare(b, pa, vote, mask, halt) && sample(b, c)) return true;
        if (attempt == 0) {
            recoverBus(b);
            IOSleep(10);
        }
    }
    return false;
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
    void number(const char *key, int64_t value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSNumber *n = OSNumber::withNumber((unsigned long long)value, 32);
        if (symbol && n) setPSProperty(symbol, n);
        OSSafeReleaseNULL(n);
        OSSafeReleaseNULL(symbol);
    }
    void flag(const char *key, bool value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        if (symbol) setPSProperty(symbol, value ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(symbol);
    }
    void string(const char *key, const char *value) {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSString *str = OSString::withCString(value);
        if (symbol && str) setPSProperty(symbol, str);
        OSSafeReleaseNULL(str);
        OSSafeReleaseNULL(symbol);
    }
public:
    static void run(void *ctx, wait_result_t) {
        auto *self = static_cast<XueyingBattery *>(ctx);
        bool published = false;
        bool serialPublished = false;
        int rootAcSent = -1;
        uint32_t cycles = 0, okSamples = 0, errCount = 0, toCount = 0;
        unsigned lastSoc = 999;
        int lastExt = -1, lastChg = -1, lastFull = -1;
        unsigned ticksSinceUpdate = 0;
        unsigned probe = 1, audio = 0;
        PE_parse_boot_argn("amps", &probe, sizeof probe);
        PE_parse_boot_argn("audio", &audio, sizeof audio);
        if (probe && !audio) probeAmps();
        for (;;) {
            if (sheng_system_sleeping) {IOSleep(1000); continue;}
            Cell a = {}, b = {};
            const bool first = sampleGauge(mainGauge, 0x880000, 0x52010, 0x1f, 0x1e004, a);
            const bool second = sampleGauge(subGauge, 0x98c000, 0x52008, (3u << 7) | (1u << 13), 0x17058, b);
            native_battery_raw[1] = first ? (int)a.soc : -1;
            native_battery_raw[2] = first ? (int)a.mv : 0;
            native_battery_raw[3] = second ? (int)b.soc : -1;
            native_battery_raw[4] = second ? (int)b.mv : 0;
            native_battery_raw[7] = first | (second << 1);
            native_battery_stats[6] = (int32_t)(++cycles);
            uint64_t deadline = 0;
            if (first && second && a.canSource() && b.canSource())
                clock_interval_to_deadline(12, 1000000000, &deadline);
            __atomic_store_n(&safeUntil, deadline, __ATOMIC_RELEASE);
            if (first || second) {
                unsigned soc = wave4::combinedSoc(a, first, b, second);
                unsigned mv = wave4::combinedMv(a, first, b, second);
                int ma = (first ? a.ma : 0) + (second ? b.ma : 0);
                unsigned maxDk = (first && second) ? (a.deciKelvin > b.deciKelvin ? a.deciKelvin : b.deciKelvin)
                                                   : (first ? a.deciKelvin : b.deciKelvin);
                int temp = wave4::tempCentiC(maxDk);
                unsigned rawMah = 0, fullMah = 0;
                wave4::combinedMah(a, first, b, second, soc, rawMah, fullMah);
                int ext = wave4_external_power();
                bool extConnected = (ext >= 0) ? (ext == 1) : (ma > 50);
                bool isCharging = extConnected && ma > 15;
                bool fullyCharged = extConnected && soc >= 100 && ma <= 15;
                bool warn = !extConnected && soc <= 15;
                bool crit = !extConnected && soc <= 5;
                native_battery_stats[0] = 4;
                native_battery_stats[1] = (int32_t)soc;
                native_battery_stats[2] = (int32_t)mv;
                native_battery_stats[3] = ma;
                native_battery_stats[4] = temp;
                native_battery_stats[5] = 1 | (extConnected << 1) | (isCharging << 2) | (fullyCharged << 3);
                native_battery_stats[7] = (int32_t)(++okSamples);
                native_battery_stats[8] = (int32_t)(toCount | (errCount << 16));
                native_battery_stats[11] = (int32_t)fullMah;
                native_battery_stats[12] = (int32_t)wave4::kDesignMah;
                native_battery_raw[0] = (int32_t)soc;
                native_battery_raw[5] = temp;
                native_battery_raw[6] = ma;
                native_battery_raw[8] = 0;
                self->setBatteryInstalled(true);
                self->setExternalConnected(extConnected);
                self->setExternalChargeCapable(extConnected);
                self->flag("AppleRawExternalConnected", extConnected);
                self->setIsCharging(isCharging);
                self->flag("FullyCharged", fullyCharged);
                self->setAtWarnLevel(warn);
                self->setAtCriticalLevel(crit);
                self->setCurrentCapacity(soc);
                self->setMaxCapacity(100);
                self->setVoltage(mv);
                self->setAmperage(ma);
                self->setTimeRemaining(wave4::estimateTimeMinutes(isCharging, rawMah, fullMah, ma));
                self->setAdapterInfo(extConnected ? 1 : 0);
                if (!serialPublished) {
                    if (const OSSymbol *ser = OSSymbol::withCString("XUEYING-BAT-0001")) {
                        self->setSerial(const_cast<OSSymbol *>(ser));
                        ser->release();
                        serialPublished = true;
                    }
                }
                self->string(kIOPMPSBatteryHealthKey, "Good");
                self->number("PermanentFailureStatus", 0);
                self->number("InstantAmperage", ma);
                self->number("Temperature", temp);
                self->number("AppleRawCurrentCapacity", rawMah);
                self->number("AppleRawMaxCapacity", fullMah);
                self->number("NominalChargeCapacity", fullMah);
                self->number("DesignCapacity", wave4::kDesignMah);
                if (OSDictionary *bdata = OSDictionary::withCapacity(6)) {
                    const auto putNum = [&](const char *k, int64_t v) {
                        OSNumber *n = OSNumber::withNumber((unsigned long long)v, 32);
                        if (n) {bdata->setObject(k, n); n->release();}
                    };
                    putNum("DesignCapacity", wave4::kDesignMah);
                    putNum("NominalChargeCapacity", fullMah);
                    putNum("FullChargeCapacity", fullMah);
                    putNum("CycleCount", 0);
                    putNum("PermanentFailureStatus", 0);
                    putNum("StateOfCharge", soc);
                    if (const OSSymbol *key = OSSymbol::withCString("BatteryData")) {
                        self->setPSProperty(key, bdata);
                        key->release();
                    }
                    bdata->release();
                }
                if (OSDictionary *cdata = OSDictionary::withCapacity(3)) {
                    const auto putNum = [&](const char *k, uint32_t v) {
                        OSNumber *n = OSNumber::withNumber((unsigned long long)v, 32);
                        if (n) {cdata->setObject(k, n); n->release();}
                    };
                    putNum("IsCharging", isCharging ? 1u : 0u);
                    putNum("NotChargingReason", (!extConnected || isCharging) ? 0u : 1u);
                    putNum("SlowChargingReason", 0u);
                    if (const OSSymbol *key = OSSymbol::withCString("ChargerData")) {
                        self->setPSProperty(key, cdata);
                        key->release();
                    }
                    cdata->release();
                }
                if (OSDictionary *adapter = OSDictionary::withCapacity(4)) {
                    if (OSNumber *family = OSNumber::withNumber(extConnected ? 0xe000400au : 0u, 32)) {
                        adapter->setObject(kIOPMPSAdapterDetailsFamilyKey, family);
                        family->release();
                    }
                    if (extConnected) {
                        OSNumber *w = OSNumber::withNumber(5u, 32);
                        OSNumber *vmv = OSNumber::withNumber(5000u, 32);
                        OSNumber *vma = OSNumber::withNumber(1000u, 32);
                        if (w) {adapter->setObject(kIOPMPSAdapterDetailsWattsKey, w); w->release();}
                        if (vmv) {adapter->setObject(kIOPMPSAdapterDetailsVoltage, vmv); vmv->release();}
                        if (vma) {adapter->setObject(kIOPMPSAdapterDetailsAmperageKey, vma); vma->release();}
                    }
                    if (const OSSymbol *key = OSSymbol::withCString(kIOPMPSAdapterDetailsKey)) {
                        self->setPSProperty(key, adapter);
                        key->release();
                    }
                    adapter->release();
                }
                if (ext >= 0) {
                    const int ac = ext == 1 ? 1 : 0;
                    if (sheng_power_policy_set_ac) sheng_power_policy_set_ac(ac);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
                    if (IOPMrootDomain *root = IOService::getPMRootDomain()) {
                        if (rootAcSent != ac) {
                            rootAcSent = ac;
                            root->receivePowerNotification(ac ? (kIOPMSetACAdaptorConnected | kIOPMSetValue)
                                                              : kIOPMSetACAdaptorConnected);
                        }
                    }
#endif
                }
                const bool edge = !published || soc != lastSoc || (int)extConnected != lastExt ||
                                  (int)isCharging != lastChg || (int)fullyCharged != lastFull;
                if (edge || ++ticksSinceUpdate >= 3) {
                    self->updateStatus();
                    ticksSinceUpdate = 0;
                    lastSoc = soc;
                    lastExt = (int)extConnected;
                    lastChg = (int)isCharging;
                    lastFull = (int)fullyCharged;
                }
                if (!published) {self->registerService(); published = true;}
            } else {
                ++errCount;
                if (mainGauge.geni.error == GeniErrTimeout || subGauge.geni.error == GeniErrTimeout)
                    ++toCount;
                native_battery_stats[0] = -2;
                native_battery_stats[8] = (int32_t)(toCount | (errCount << 16));
                native_battery_raw[8] = (int32_t)((mainGauge.geni.error << 8) | subGauge.geni.error);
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
