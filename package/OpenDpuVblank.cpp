// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lean OnePlus Open (xueying / SM8550 DPU 9.0) hardware VBlank IRQ provider on GIC SPI 83.
//   - Auto-detects video mode (INTF_1_VSYNC bit 27) vs CMD mode (INTF_1_TEAR RD_PTR bit 0).
//   - Runs a 50 ms fail-safe self-test at probe time: only reports ready if >= 2 HW IRQs fire,
//     otherwise keeps NativeLegacyDisplay on its smooth 60 Hz software timer.
//   - Independently services external DP INTF_0 VSYNC (bit 25) and UNDERRUN (bit 24).
// Does NOT touch panel DCS/power/bias (owned exclusively by OpenPanel.cpp) and does NOT
// redefine native_external_display_active (owned by ShengExternalDisplay.cpp / BootOptional.h).
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
int armcpu_spi_attach(uint32_t intid, bool edge, void (*fn)(void *), void *ctx,
                      uint32_t *outCpu, uint64_t *outAffinity) __attribute__((weak_import));
}

namespace {
constexpr uint64_t kMdssBase = 0x0ae00000ull;
constexpr uint64_t kMdssSize = 0x1000ull;
constexpr uint64_t kMdpBase  = 0x0ae01000ull;
constexpr uint64_t kMdpSize  = 0x8f000ull;

constexpr uint32_t kMdssGicIntId      = 32u + 83u;
constexpr uint32_t kMdssHwIntrStatus  = 0x010u;
constexpr uint32_t kMdssIntrMdp       = 1u << 0;

constexpr uint32_t kMdpIntrEn         = 0x010u;
constexpr uint32_t kMdpIntrStatus     = 0x014u;
constexpr uint32_t kMdpIntrClear      = 0x018u;
constexpr uint32_t kIrqIntf0Underrun  = 1u << 24;
constexpr uint32_t kIrqIntf0Vsync     = 1u << 25;
constexpr uint32_t kIrqIntf1Vsync     = 1u << 27;

constexpr uint32_t kIntf1Off          = 0x35000u;
constexpr uint32_t kIntf1TimingEn     = 0x000u;
constexpr uint32_t kIntf1TearOff      = 0x35800u;
constexpr uint32_t kTearIntrEn        = 0x000u;
constexpr uint32_t kTearIntrStatus    = 0x004u;
constexpr uint32_t kTearIntrClear     = 0x008u;
constexpr uint32_t kTearRdPtrBit      = 1u << 0;

constexpr uint32_t kMaxSpurious       = 50000u;

struct Region {
    IOMemoryMap *map = nullptr;
    uintptr_t va = 0;
};

struct VblankState {
    Region mdss;
    Region mdp;
    bool useTear = false;
    bool attached = false;
    bool vblankReady = false;
    bool extIrqReady = false;

    uint32_t intWanted = 0;
    uint32_t faulted = 0;
    uint32_t spurious = 0;
    uint64_t intCount = 0;
    uint64_t lastIntAbs = 0;
    void (*volatile intCb)(void *) = nullptr;
    void *volatile intCtx = nullptr;

    uint32_t extWanted = 0;
    uint32_t extCount = 0;
    uint32_t extUnderrun = 0;
    uint64_t lastExtAbs = 0;
    void (*volatile extCb)(uint64_t, uint64_t, void *) = nullptr;
    void *volatile extCtx = nullptr;
};

VblankState gVb;

bool mapRegion(Region &r, uint64_t base, uint64_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(base, size);
    r.map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    r.va = r.map ? static_cast<uintptr_t>(r.map->getVirtualAddress()) : 0;
    return r.va != 0;
}

inline uint32_t rd32(uintptr_t base, uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}

inline void wr32(uintptr_t base, uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(base + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

void applyInternalHw(bool enable) {
    if (!gVb.mdp.va || __atomic_load_n(&gVb.faulted, __ATOMIC_ACQUIRE) != 0u) return;
    if (gVb.useTear) {
        const uint32_t cur = rd32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn);
        if (enable) {
            wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrClear, kTearRdPtrBit);
            wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn, cur | kTearRdPtrBit);
        } else {
            wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn, cur & ~kTearRdPtrBit);
            wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrClear, kTearRdPtrBit);
        }
    } else {
        const uint32_t cur = rd32(gVb.mdp.va, kMdpIntrEn);
        if (enable) {
            wr32(gVb.mdp.va, kMdpIntrClear, kIrqIntf1Vsync);
            wr32(gVb.mdp.va, kMdpIntrEn, cur | kIrqIntf1Vsync);
        } else {
            wr32(gVb.mdp.va, kMdpIntrEn, cur & ~kIrqIntf1Vsync);
            wr32(gVb.mdp.va, kMdpIntrClear, kIrqIntf1Vsync);
        }
    }
}

void mdssIrq(void *) {
    if (!gVb.mdp.va || !gVb.mdss.va) return;
    const uint32_t top = rd32(gVb.mdss.va, kMdssHwIntrStatus);
    if ((top & kMdssIntrMdp) == 0u) {
        if (__atomic_fetch_add(&gVb.spurious, 1u, __ATOMIC_RELAXED) > kMaxSpurious) {
            __atomic_store_n(&gVb.faulted, 1u, __ATOMIC_RELEASE);
            wr32(gVb.mdp.va, kMdpIntrEn, rd32(gVb.mdp.va, kMdpIntrEn) &
                 ~(kIrqIntf1Vsync | kIrqIntf0Vsync | kIrqIntf0Underrun));
            wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn,
                 rd32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn) & ~kTearRdPtrBit);
        }
        return;
    }

    bool handled = false;
    if (gVb.useTear) {
        const uint32_t tearSt = rd32(gVb.mdp.va, kIntf1TearOff + kTearIntrStatus);
        if ((tearSt & kTearRdPtrBit) != 0u) {
            wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrClear, kTearRdPtrBit);
            const uint64_t tAbs = mach_absolute_time();
            __atomic_store_n(&gVb.lastIntAbs, tAbs, __ATOMIC_RELEASE);
            __atomic_fetch_add(&gVb.intCount, 1u, __ATOMIC_RELAXED);
            void (*cb)(void *) = __atomic_load_n(&gVb.intCb, __ATOMIC_ACQUIRE);
            void *ctx = __atomic_load_n(&gVb.intCtx, __ATOMIC_ACQUIRE);
            if (cb) cb(ctx);
            handled = true;
        }
    }

    const uint32_t mdpSt = rd32(gVb.mdp.va, kMdpIntrStatus);
    if (!gVb.useTear && (mdpSt & kIrqIntf1Vsync) != 0u) {
        wr32(gVb.mdp.va, kMdpIntrClear, kIrqIntf1Vsync);
        const uint64_t tAbs = mach_absolute_time();
        __atomic_store_n(&gVb.lastIntAbs, tAbs, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gVb.intCount, 1u, __ATOMIC_RELAXED);
        void (*cb)(void *) = __atomic_load_n(&gVb.intCb, __ATOMIC_ACQUIRE);
        void *ctx = __atomic_load_n(&gVb.intCtx, __ATOMIC_ACQUIRE);
        if (cb) cb(ctx);
        handled = true;
    }
    if ((mdpSt & kIrqIntf0Vsync) != 0u) {
        wr32(gVb.mdp.va, kMdpIntrClear, kIrqIntf0Vsync);
        const uint64_t tAbs = mach_absolute_time();
        const uint64_t tCont = mach_continuous_time();
        __atomic_store_n(&gVb.lastExtAbs, tAbs, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gVb.extCount, 1u, __ATOMIC_RELAXED);
        void (*ecb)(uint64_t, uint64_t, void *) = __atomic_load_n(&gVb.extCb, __ATOMIC_ACQUIRE);
        void *eCtx = __atomic_load_n(&gVb.extCtx, __ATOMIC_ACQUIRE);
        if (ecb) ecb(tAbs, tCont, eCtx);
        handled = true;
    }
    if ((mdpSt & kIrqIntf0Underrun) != 0u) {
        wr32(gVb.mdp.va, kMdpIntrClear, kIrqIntf0Underrun);
        if (__atomic_fetch_add(&gVb.extUnderrun, 1u, __ATOMIC_RELAXED) >= 64u) {
            wr32(gVb.mdp.va, kMdpIntrEn, rd32(gVb.mdp.va, kMdpIntrEn) & ~kIrqIntf0Underrun);
        }
        handled = true;
    }
    if (!handled && __atomic_fetch_add(&gVb.spurious, 1u, __ATOMIC_RELAXED) > kMaxSpurious) {
        __atomic_store_n(&gVb.faulted, 1u, __ATOMIC_RELEASE);
        wr32(gVb.mdp.va, kMdpIntrEn, rd32(gVb.mdp.va, kMdpIntrEn) &
             ~(kIrqIntf1Vsync | kIrqIntf0Vsync | kIrqIntf0Underrun));
        wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn,
             rd32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn) & ~kTearRdPtrBit);
    }
}
} // namespace

extern "C" void open_dpu_vblank_probe(void) {
    if (gVb.attached) return;
    unsigned vbEn = 1u;
    PE_parse_boot_argn("dpu-vblank", &vbEn, sizeof vbEn);
    unsigned dpLvl = 0u;
    PE_parse_boot_argn("dp", &dpLvl, sizeof dpLvl);
    if (!vbEn && dpLvl < 3u) return;
    if (!&armcpu_spi_attach) return;
    if (!mapRegion(gVb.mdss, kMdssBase, kMdssSize) || !mapRegion(gVb.mdp, kMdpBase, kMdpSize)) {
        IOLog("open-vblank: mmio map failed\n");
        return;
    }
    const uint32_t intf1En = rd32(gVb.mdp.va, kIntf1Off + kIntf1TimingEn);
    gVb.useTear = (intf1En == 0u);

    const uint32_t irqBits = kIrqIntf1Vsync | kIrqIntf0Vsync | kIrqIntf0Underrun;
    wr32(gVb.mdp.va, kMdpIntrEn, rd32(gVb.mdp.va, kMdpIntrEn) & ~irqBits);
    wr32(gVb.mdp.va, kMdpIntrClear, irqBits);
    wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn,
         rd32(gVb.mdp.va, kIntf1TearOff + kTearIntrEn) & ~kTearRdPtrBit);
    wr32(gVb.mdp.va, kIntf1TearOff + kTearIntrClear, kTearRdPtrBit);

    if (armcpu_spi_attach(kMdssGicIntId, false, mdssIrq, nullptr, nullptr, nullptr) != 0) {
        IOLog("open-vblank: spi %u attach failed\n", kMdssGicIntId);
        return;
    }
    gVb.attached = true;
    gVb.extIrqReady = true;

    if (vbEn) {
        const uint64_t before = __atomic_load_n(&gVb.intCount, __ATOMIC_ACQUIRE);
        applyInternalHw(true);
        IOSleep(50);
        applyInternalHw(false);
        const uint64_t got = __atomic_load_n(&gVb.intCount, __ATOMIC_ACQUIRE) - before;
        if (got >= 2u && __atomic_load_n(&gVb.faulted, __ATOMIC_ACQUIRE) == 0u) {
            gVb.vblankReady = true;
            IOLog("open-vblank: ready mode=%s cnt=%llu\n", gVb.useTear ? "tear" : "vsync", (unsigned long long)got);
        } else {
            gVb.vblankReady = false;
            IOLog("open-vblank: no hw irq (mode=%s, cnt=%llu), keeping sw 60Hz timer\n",
                  gVb.useTear ? "tear" : "vsync", (unsigned long long)got);
        }
    } else {
        IOLog("open-vblank: disabled by boot-arg (ext dp irq ready)\n");
    }
}

extern "C" int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) {
    if (!gVb.vblankReady) return -1;
    __atomic_store_n(&gVb.intCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&gVb.intCb, cb, __ATOMIC_RELEASE);
    return 0;
}

extern "C" void sheng_dpu_vblank_arm(bool enable) {
    if (!gVb.vblankReady) return;
    const uint32_t want = enable ? 1u : 0u;
    const uint32_t prev = __atomic_exchange_n(&gVb.intWanted, want, __ATOMIC_ACQ_REL);
    if (prev == want) return;
    applyInternalHw(enable);
}

extern "C" uint64_t sheng_dpu_vblank_last_abs(void) {
    return __atomic_load_n(&gVb.lastIntAbs, __ATOMIC_ACQUIRE);
}

extern "C" void sheng_ext_vblank_register(void (*cb)(uint64_t, uint64_t, void *), void *ctx) {
    if (!gVb.extIrqReady) return;
    __atomic_store_n(&gVb.extCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&gVb.extCb, cb, __ATOMIC_RELEASE);
}

extern "C" void sheng_ext_vblank_enable(bool on) {
    if (!gVb.extIrqReady || !gVb.mdp.va) return;
    const uint32_t bits = kIrqIntf0Vsync | kIrqIntf0Underrun;
    __atomic_store_n(&gVb.extWanted, on ? 1u : 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&gVb.faulted, __ATOMIC_ACQUIRE) != 0u) return;
    const uint32_t cur = rd32(gVb.mdp.va, kMdpIntrEn);
    if (on) {
        __atomic_store_n(&gVb.extUnderrun, 0u, __ATOMIC_RELAXED);
        wr32(gVb.mdp.va, kMdpIntrClear, bits);
        wr32(gVb.mdp.va, kMdpIntrEn, cur | bits);
    } else {
        wr32(gVb.mdp.va, kMdpIntrEn, cur & ~bits);
        wr32(gVb.mdp.va, kMdpIntrClear, bits);
    }
}

extern "C" uint32_t sheng_ext_vblank_count(void) {
    return __atomic_load_n(&gVb.extCount, __ATOMIC_ACQUIRE);
}

extern "C" uint32_t sheng_ext_underrun_count(void) {
    return __atomic_load_n(&gVb.extUnderrun, __ATOMIC_ACQUIRE);
}
