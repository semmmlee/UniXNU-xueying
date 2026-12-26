// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS CoreBrightness / AppleARMBacklight service for OnePlus Open (AC052 P 3 A0003 OLED via DSI0 DCS 0x51).
// Publishes AppleARMBacklight conformance on arm64e (PAC-safe getMetaClass impersonation), drives OpenPanel.cpp
// on a dedicated IOWorkLoop without blocking WindowServer/corebrightnessd, and blanks the OLED panel to true
// black (DCS 0x51 0x00 0x00) on display standby or system sleep.
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "ShengPowerPolicy.h"

extern "C" {
extern volatile int32_t native_backlight_stats[16];
volatile int32_t native_backlight_request[6];
extern int open_panel_open(void);
extern int open_panel_level(uint32_t level);
extern void open_cover_panel_off(void);
extern void sheng_als_notify_manual(int32_t nits_16_16) __attribute__((weak_import));
extern void sheng_als_notify_display(int active) __attribute__((weak_import));
}

#ifdef __APPLE__
#define OPEN_BL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define OPEN_BL_RO_CONST
#endif

namespace {
constexpr uint32_t kMinLevel = 16u;
constexpr uint32_t kDefaultLevel = 1638u;  // oplus,dsi-brightness-default-level (0x0666)
constexpr uint32_t kMaxLevel = 3059u;      // oplus,dsi-bl-normal-max-level (0x0bf3)
constexpr uint32_t kMinNits = 2u;
constexpr uint32_t kMinMilliNits = 2000u;
constexpr uint32_t kMidNits = 127u;
constexpr uint32_t kMaxNits = 500u;
constexpr uint32_t kStepMs = 16u;

// 17-entry perceptual marketing curve in signed 16.16 nits: 2*65536 + 498*256*i*i for i = 0..16.
static const int32_t kMacMarketingTable[17] OPEN_BL_RO_CONST = {
    0x00020000, 0x0003f200, 0x0009c800, 0x00138200,
    0x00212000, 0x0032a200, 0x00480800, 0x00615200,
    0x007e8000, 0x009f9200, 0x00c48800, 0x00ed6200,
    0x011a2000, 0x014ac200, 0x017f4800, 0x01b7b200,
    0x01f40000,
};

volatile uint64_t gRequest;
volatile uint32_t gDisplayOff;
volatile uint32_t gSystemAsleep;
IOTimerEventSource *volatile gStateTimer;
IOTimerEventSource *volatile gRequestTimer;

void bump(int index) {
    native_backlight_stats[index] = native_backlight_stats[index] + 1;
}
void fail(int step, int error) {
    native_backlight_stats[9] = error;
    native_backlight_stats[0] = -step;
}
}  // namespace

class ShengBacklight : public IOService {
    OSDeclareDefaultStructors(ShengBacklight)

    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *fade = nullptr;
    IOTimerEventSource *request = nullptr;
    IOTimerEventSource *stateTimer = nullptr;
    uint32_t level = kDefaultLevel;
    uint32_t from = kDefaultLevel;
    uint32_t to = kDefaultLevel;
    int32_t writtenLevel = -1;
    uint64_t start = 0;
    uint64_t period = 0;

    static inline const OSMetaClass *gAppleClass = nullptr;
    static inline bool gImpersonating = false;

    static uint64_t now() { return mach_absolute_time(); }

    static uint32_t milliNitsForLevel(uint32_t value) {
        if (value == 0u) return 0u;
        if (value <= kMinLevel) return kMinMilliNits;
        if (value >= kMaxLevel) return kMaxNits * 1000u;
        const uint64_t span = kMaxNits * 1000ULL - kMinMilliNits;
        return static_cast<uint32_t>(kMinMilliNits + ((uint64_t)(value - kMinLevel) * span) / (kMaxLevel - kMinLevel));
    }

    static uint32_t levelForNits(int32_t fixed) {
        if (fixed <= 0) return 0u;
        if (fixed <= kMacMarketingTable[0]) return kMinLevel;
        if (fixed >= static_cast<int32_t>(kMaxNits << 16)) return kMaxLevel;
        const uint64_t minFixed = static_cast<uint64_t>(kMacMarketingTable[0]);
        const uint64_t maxFixed = static_cast<uint64_t>(kMaxNits) << 16;
        const uint64_t num = static_cast<uint64_t>(static_cast<uint32_t>(fixed)) - minFixed;
        const uint64_t den = maxFixed - minFixed;
        const uint32_t scaled = kMinLevel + static_cast<uint32_t>((num * (kMaxLevel - kMinLevel) + den / 2u) / den);
        return scaled < kMinLevel ? kMinLevel : scaled > kMaxLevel ? kMaxLevel : scaled;
    }

    void applyLevel(uint32_t requested) {
        const bool dark = (__atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u) ||
                          (__atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u);
        uint32_t effective = 0u;
        if (!dark && requested > 0u) {
            effective = requested > kMaxLevel ? kMaxLevel : requested;
            if (effective < kMinLevel) effective = kMinLevel;
            if (effective > SHENG_BL_MACOS_MIN_LEVEL) {
                effective = sheng_backlight_lpm_scale(effective, sheng_power_read_mode());
            }
        }
        if (static_cast<int32_t>(effective) == writtenLevel) return;
        const int rc = open_panel_level(effective);
        if (rc == 0) {
            writtenLevel = static_cast<int32_t>(effective);
            native_backlight_stats[2] = static_cast<int32_t>(effective);
            bump(15);
        } else {
            bump(5);
            native_backlight_stats[9] = rc;
        }
    }

    static void fadeStep(OSObject *owner, IOTimerEventSource *sender) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        const uint64_t elapsed = now() - self->start;
        uint32_t next = self->to;
        if (self->period > 0u && elapsed < self->period) {
            const int64_t delta = static_cast<int64_t>(self->to) - static_cast<int64_t>(self->from);
            next = static_cast<uint32_t>(static_cast<int64_t>(self->from) +
                                         (delta * static_cast<int64_t>(elapsed)) / static_cast<int64_t>(self->period));
        }
        self->level = next;
        self->applyLevel(next);
        if (next != self->to &&
            __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) == 0u) {
            sender->setTimeoutMS(kStepMs);
        }
    }

    void beginFade(uint32_t goal, uint32_t milliseconds) {
        fade->cancelTimeout();
        if (milliseconds == 0u ||
            __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u) {
            from = goal;
            to = goal;
            level = goal;
            period = 0u;
            applyLevel(goal);
            return;
        }
        from = level;
        to = goal;
        start = now();
        nanoseconds_to_absolutetime(static_cast<uint64_t>(milliseconds) * NSEC_PER_MSEC, &period);
        fadeStep(this, fade);
    }

    static void requestFired(OSObject *owner, IOTimerEventSource *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        native_backlight_request[2] = native_backlight_request[2] + 1;
        const uint64_t req = __atomic_exchange_n(&gRequest, 0ull, __ATOMIC_ACQ_REL);
        if (!(req >> 63)) return;
        native_backlight_request[3] = native_backlight_request[3] + 1;
        const uint32_t goal = static_cast<uint32_t>((req >> 16) & 0xffffu);
        const uint32_t ms = static_cast<uint32_t>(req & 0xffffu);
        self->beginFade(goal, ms);
    }

    static void stateFired(OSObject *owner, IOTimerEventSource *) {
        ShengBacklight *self = static_cast<ShengBacklight *>(owner);
        if (!self) return;
        self->fade->cancelTimeout();
        self->applyLevel(self->level);
    }

    static IOReturn sleepWake(void *, void *, UInt32 message, IOService *, void *, vm_size_t) {
        if (message == kIOMessageSystemWillSleep) {
            __atomic_store_n(&gSystemAsleep, 1u, __ATOMIC_RELEASE);
            IOLog("open backlight: system will sleep, panel dark\n");
            if (IOTimerEventSource *timer = __atomic_load_n(&gStateTimer, __ATOMIC_ACQUIRE)) timer->setTimeoutUS(1);
        } else if (message == kIOMessageSystemWillNotSleep || message == kIOMessageSystemHasPoweredOn) {
            __atomic_store_n(&gSystemAsleep, 0u, __ATOMIC_RELEASE);
            IOLog("open backlight: system awake, restoring panel\n");
            if (IOTimerEventSource *timer = __atomic_load_n(&gStateTimer, __ATOMIC_ACQUIRE)) timer->setTimeoutUS(1);
        }
        return kIOReturnSuccess;
    }

    void publish(uint32_t value) {
        OSDictionary *brightness = OSDictionary::withCapacity(3);
        OSDictionary *milliNits = OSDictionary::withCapacity(3);
        OSDictionary *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32);
        OSNumber *max = OSNumber::withNumber(static_cast<uint64_t>(kMaxLevel), 32);
        OSNumber *current = OSNumber::withNumber(static_cast<uint64_t>(value), 32);
        OSNumber *minMilli = OSNumber::withNumber(static_cast<uint64_t>(kMinMilliNits), 32);
        OSNumber *maxMilli = OSNumber::withNumber(static_cast<uint64_t>(kMaxNits) * 1000ULL, 32);
        OSNumber *currentMilli = OSNumber::withNumber(static_cast<uint64_t>(milliNitsForLevel(value)), 32);
        if (brightness && milliNits && parameters && min && max && current && minMilli && maxMilli && currentMilli) {
            brightness->setObject("min", min);
            brightness->setObject("max", max);
            brightness->setObject("value", current);
            milliNits->setObject("min", minMilli);
            milliNits->setObject("max", maxMilli);
            milliNits->setObject("value", currentMilli);
            parameters->setObject("brightness", brightness);
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(min);
        OSSafeReleaseNULL(max);
        OSSafeReleaseNULL(current);
        OSSafeReleaseNULL(minMilli);
        OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(currentMilli);
        OSSafeReleaseNULL(brightness);
        OSSafeReleaseNULL(milliNits);
        OSSafeReleaseNULL(parameters);
    }

    void publishCalibration() {
        if (OSData *marketing = OSData::withBytes(kMacMarketingTable, sizeof kMacMarketingTable)) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        if (OSData *value = OSData::withBytes(&kMacMarketingTable[16], sizeof kMacMarketingTable[16])) {
            setProperty("LmaxProduct", value);
            value->release();
        }
        const struct {
            const char *key;
            uint32_t nits;
        } products[] = {{"LminProduct", kMinNits}, {"LmidProduct", kMidNits}};
        for (const auto &product : products) {
            if (OSNumber *value = OSNumber::withNumber(product.nits, 32)) {
                setProperty(product.key, value);
                value->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct {
            const char *key;
            uint32_t nits;
        } fields[] = {
            {"lMinProduct", static_cast<uint32_t>(kMacMarketingTable[0])},
            {"lMidProduct", static_cast<uint32_t>(kMacMarketingTable[8])},
            {"lMaxProduct", static_cast<uint32_t>(kMacMarketingTable[16])},
            {"lMinPanel", static_cast<uint32_t>(kMacMarketingTable[0])},
            {"lMidPanel", static_cast<uint32_t>(kMacMarketingTable[8])},
            {"lMaxPanel", static_cast<uint32_t>(kMacMarketingTable[16])},
        };
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber(field.nits, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }

#if !__has_feature(ptrauth_calls)
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) { return gAppleClass; }
#endif

    bool impersonate() {
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gAppleClass) return false;
#if __has_feature(ptrauth_calls)
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#else
        enum { kSlots = 320, kGetMetaClass = 7 };
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
#endif
    }

    void publishFirst() {
        level = to = from = kDefaultLevel;
        uint32_t control = 1u;
        PE_parse_boot_argn("backlight-control", &control, sizeof control);
        if (control == 1u && impersonate()) {
            setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
            setProperty("backlight-control", true);
            const uint8_t force = 1u;
            if (OSData *data = OSData::withBytes(&force, sizeof force)) {
                setProperty("force-brightness-control", data);
                data->release();
            }
        }
        const bool impersonated = (control == 1u && gAppleClass != nullptr);
        publishCalibration();
        publish(level);
        registerService();
        native_backlight_stats[0] = impersonated ? 4 : 3;
        if (__atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u) {
            stateTimer->setTimeoutUS(1);
        }
    }

public:
    bool startPanel() {
        loop = IOWorkLoop::workLoop();
        fade = IOTimerEventSource::timerEventSource(this, &ShengBacklight::fadeStep);
        request = IOTimerEventSource::timerEventSource(this, &ShengBacklight::requestFired);
        stateTimer = IOTimerEventSource::timerEventSource(this, &ShengBacklight::stateFired);
        if (!loop || !fade || !request || !stateTimer) return false;
        if (loop->addEventSource(fade) || loop->addEventSource(request) || loop->addEventSource(stateTimer)) {
            return false;
        }
        __atomic_store_n(&gStateTimer, stateTimer, __ATOMIC_RELEASE);
        __atomic_store_n(&gRequestTimer, request, __ATOMIC_RELEASE);
        if (!registerSleepWakeInterest(&sleepWake, nullptr, nullptr)) {
            IOLog("open backlight: no sleep/wake interest\n");
        }
        native_backlight_stats[3] = static_cast<int32_t>(kDefaultLevel);
        native_backlight_stats[4] = -1;
        native_backlight_stats[0] = 2;
        publishFirst();
        return true;
    }

    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        uint32_t goal = 0u;
        uint64_t milliseconds = 0u;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
            const int32_t requestedNits = static_cast<int32_t>(nits->unsigned32BitValue());
            goal = levelForNits(requestedNits);
            if (&sheng_als_notify_manual && requestedNits > 0) sheng_als_notify_manual(requestedNits);
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject("FadePeriod"));
            const int32_t requested = static_cast<int32_t>(brightness->unsigned32BitValue());
            goal = requested < 0 ? 0u : static_cast<uint32_t>(requested) > kMaxLevel ? kMaxLevel : static_cast<uint32_t>(requested);
            milliseconds = fadePeriod ? ((static_cast<uint64_t>(fadePeriod->unsigned32BitValue()) * 1000ULL) >> 16) : 0u;
            if (milliseconds > 5000u) milliseconds = 5000u;
            if (&sheng_als_notify_manual && goal > 0u) {
                sheng_als_notify_manual(static_cast<int32_t>((static_cast<uint64_t>(milliNitsForLevel(goal)) << 16) / 1000u));
            }
        } else {
            return kIOReturnSuccess;
        }
        bump(1);
        native_backlight_request[0] = static_cast<int32_t>(goal);
        native_backlight_request[1] = static_cast<int32_t>(milliseconds);
        __atomic_store_n(&gRequest, (1ull << 63) | (static_cast<uint64_t>(goal) << 16) | milliseconds, __ATOMIC_RELEASE);
        request->setTimeoutUS(1);
        publish(goal);
        return kIOReturnSuccess;
    }

    static void applyAls(int32_t nits_16_16) {
        if (__atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) != 0u) {
            return;
        }
        IOTimerEventSource *req = __atomic_load_n(&gRequestTimer, __ATOMIC_ACQUIRE);
        if (!req) return;
        const uint32_t goal = levelForNits(nits_16_16);
        if (goal < kMinLevel) return;
        const uint32_t fadeMs = 400u;
        __atomic_store_n(&gRequest, (1ull << 63) | (static_cast<uint64_t>(goal) << 16) | fadeMs, __ATOMIC_RELEASE);
        req->setTimeoutUS(1);
    }
};

#if __has_feature(ptrauth_calls)
ShengBacklight::MetaClass ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::metaClass = &ShengBacklight::gMetaClass;
const OSMetaClass * const ShengBacklight::superClass = &IOService::gMetaClass;
ShengBacklight::ShengBacklight(const OSMetaClass *meta) : IOService(meta) {}
ShengBacklight::~ShengBacklight() {}
const OSMetaClass *ShengBacklight::getMetaClass() const {
    return __atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleClass ? gAppleClass : &gMetaClass;
}
OSMetaClassConstructorInit(ShengBacklight, IOService, )
OSDefineDefaultStructors(ShengBacklight, IOService)
#else
OSDefineMetaClassAndStructors(ShengBacklight, IOService)
#endif

extern "C" void sheng_backlight_set_als(int32_t nits_16_16) {
    ShengBacklight::applyAls(nits_16_16);
}

extern "C" uint64_t sheng_als_now_ms(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / NSEC_PER_MSEC;
}

extern "C" void sheng_display_standby_notify(bool off) {
    const uint32_t next = off ? 1u : 0u;
    const uint32_t prev = __atomic_exchange_n(&gDisplayOff, next, __ATOMIC_ACQ_REL);
    if (&sheng_als_notify_display) {
        const int active = (!off && __atomic_load_n(&gSystemAsleep, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
        sheng_als_notify_display(active);
    }
    if (prev != next) {
        IOLog("open backlight: display %s\n", off ? "off" : "on");
        if (IOTimerEventSource *timer = __atomic_load_n(&gStateTimer, __ATOMIC_ACQUIRE)) {
            timer->setTimeoutUS(1);
        }
    }
}

extern "C" void sheng_backlight_policy_refresh(void) {
    if (IOTimerEventSource *timer = __atomic_load_n(&gStateTimer, __ATOMIC_ACQUIRE)) {
        timer->setTimeoutUS(1);
    }
}

extern "C" void open_backlight_start(void) {
    if (open_panel_open()) {
        fail(1, -19);
        return;
    }
    open_cover_panel_off();
    native_backlight_stats[0] = 1;
    ShengBacklight *backlight = OSTypeAlloc(ShengBacklight);
    if (!backlight || !backlight->init() || !backlight->attach(IOService::getPlatform()) || !backlight->startPanel()) {
        if (backlight) backlight->release();
        fail(3, -19);
        return;
    }
    backlight->release();
}
