// SPDX-License-Identifier: BSD-2-Clause-Patent
// Triple-speaker playback driver for OnePlus Open (CPH2551 / xueying, SM8550).
// Drives AudioReach SPF Secondary TDM (4-slot 32-bit 48 kHz, 6.144 MHz BCLK) into
// three NXP TFA9873 B0 amplifiers on QUPv3 SE6 (0x00A98000):
//   0x34 (Top-Left,  Slot 0): +Left
//   0x35 (Bottom,    Slot 1): +Right
//   0x36 (Top-Right, Slot 2): -Left (180-deg PCB polarity correction)
// Boot argument `audio`:
//   bit 0 (1): publish ShengAudio service for macOS CoreAudio HAL plug-in
//   bit 1 (2): play a brief 750 Hz test tone before serving (audio-tone-ms, audio-atten)
// Requires `adsp=2`. Speaker protection (BYHWCLIP=0, 82 Hz HPF, C1 soft limiter,
// 2 ms fade-in/out, clean PWDN on stop/mute/sleep) is always enabled.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSSharedPtr.h>
#include <libkern/OSKextLib.h>
#include <kern/thread.h>
#include <kern/sched.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
// osfmk/kern/sched.h and bsd/sys/param.h (via RootDomain.h) both define MAXPRI.
#undef MAXPRI
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#include "AppsSmmuLock.h"
#include "XueyingAudio.h"
#include "XueyingTfa9873.h"
extern "C" {
#include "ShengAdsp.h"
#include "ShengGpr.h"
#include "XueyingAudioReach.h"
#include "ShengAudioStream.h"
#include "GeniI2c.h"
#include "QcomRpmh.h"
#include "TouchBoard.h"
#include "SmmuBypass.h"
#include "ShengAudioAbi.h"
}

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_audio_service_static_init(void) __asm__("__GLOBAL__sub_I_ShengAudioService.cpp");
extern "C" void sheng_audio_service_start(void);
extern "C" kern_return_t kernel_thread_start_priority(thread_continue_t, void *, integer_t, thread_t *);
extern "C" bool sm8550_gcc_update32(volatile uint32_t *, uint32_t, uint32_t) __attribute__((weak_import));
extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));

// Exported telemetry symbols read by BootLog.c and ShengAudioService.cpp.
extern "C" {
volatile int32_t native_audio_stats[16];
volatile uint32_t native_audio_amps[6][4];
volatile int32_t native_audio_sync[5] = {0, 0x7fffffff, -0x7fffffff, 0, 0};
volatile uint64_t native_audio_requests[17];
volatile int32_t native_audio_passed;
volatile uint64_t native_audio_pa;
volatile uint32_t sheng_audio_muted;
volatile int32_t native_mic_stats[16];
volatile uint32_t native_mic_regs[16];
volatile int32_t native_mic_capture[8];
}

namespace {
constexpr uint32_t kAudioOutputMuted = 1u << 4;
constexpr uint32_t kIntentSize = GPR_MAX_PACKET, kIntentCount = 20, kRing = 16, kMessage = GPR_MAX_PACKET;
constexpr uint32_t kPort = 0x2001u;
constexpr uint32_t kRate = SHENG_AUDIO_RATE;
constexpr uint32_t kChannels = SHENG_AUDIO_OUT_CHANNELS;
constexpr uint32_t kRingFrames = SHENG_AUDIO_RING_FRAMES;
constexpr uint32_t kPeriodFrames = xueying_audio::periodFrames; // 96 frames = 2 ms @ 48 kHz
constexpr uint32_t kPeriodBytes = sizeof(xueying_audio::Period); // 1536 B
constexpr uint32_t kSlots = 8u;
constexpr uint32_t kInFlightMax = 4u; // 8 ms FIFO
constexpr uint32_t kLeadFrames = 4u * kPeriodFrames; // 8 ms write-ahead
constexpr uint32_t kBufferBytes = 64u * 1024u;
constexpr uint32_t kKeepMs = 5000u;
constexpr uint64_t kLowBufferPa = 0xd0000000ULL;
constexpr uint64_t kGccBase = 0x00100000ULL;
constexpr uint64_t kTlmmBase = 0x0f100000ULL;
constexpr uint64_t kSmmuBase = 0x15000000ULL;
constexpr uint64_t kLpassTlmm = 0x06e80000ULL;
constexpr uint64_t kLpassSlew = 0x0725a000ULL;
constexpr uint64_t kTxMacro = 0x06ae0000ULL;
constexpr uint64_t kVaMacro = 0x06d44000ULL;
constexpr uint64_t kSwrTx = 0x06d30000ULL;
constexpr unsigned kWcdResetPin = 108u;
constexpr uint32_t kCapOffset = 32768u;
constexpr uint32_t kCapPeriodFrames = SHENG_AUDIO_PERIOD_FRAMES;
constexpr uint32_t kCapBytes = kCapPeriodFrames * 2u;
constexpr uint32_t kCapSlots = 8u;
constexpr uint32_t kCapInFlightMax = 4u;
constexpr uint32_t kInLeadFrames = 4u * kCapPeriodFrames;
const uint32_t kMicUp[2] = {XAR_SG_MIC, XAR_SG_CAPTURE};
const uint32_t kMicDown[2] = {XAR_SG_CAPTURE, XAR_SG_MIC};
constexpr uint16_t kStreams[] = {0x1001u, 0x1081u, 0x1061u};

const int16_t kSine[64] = {
    0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212,
    0, -3212, -6393, -9512, -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212
};

struct Region { OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0; };

bool mapRegion(uint64_t phys, uint64_t length, Region &region, IOOptionBits cache = kIOMapInhibitCache) {
    const uint64_t granule = PAGE_SIZE;
    const uint64_t offset = phys & (granule - 1u);
    const uint64_t span = (length + offset + granule - 1u) & ~(granule - 1u);
    IODeviceMemory *memory = IODeviceMemory::withRange(phys - offset, span);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | cache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress() + offset) : 0;
    return region.va != 0;
}

inline uint32_t rd32(uintptr_t base, uint32_t reg) {
    return *reinterpret_cast<volatile uint32_t *>(base + reg);
}
inline void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void cacheClean(const void *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15u);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1u), end = reinterpret_cast<uintptr_t>(p) + len;
         a < end; a += line) {
        __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) { return rd32(reinterpret_cast<uintptr_t>(ctx), reg); }
void ioWr(void *ctx, uint32_t reg, uint32_t value) { wr32(reinterpret_cast<uintptr_t>(ctx), reg, value); }
uint32_t smmuRd(void *ctx, unsigned o) { return rd32(reinterpret_cast<uintptr_t>(ctx), o); }
void smmuWr(void *ctx, unsigned o, uint32_t v) { wr32(reinterpret_cast<uintptr_t>(ctx), o, v); }

uint64_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}
void stage(int step) { native_audio_stats[0] = step; }
void fail(int step) { native_audio_stats[0] = -step; }

struct Audio {
    Region gccVote, gcc18, gcc23, smmu, se6Map;
    Region swrMap, txMacroMap, vaMacroMap;
    uint8_t swrId;
    Region pins[10];
    unsigned pinCount;
    GeniI2c se6;
    Region low;
    uint8_t *bufferVa;
    uint64_t bufferPa, dspAddr;
    ShengAdspChannel *channel;
    IOLock *lock;
    IOSimpleLock *ringLock;
    struct RingSlot { uint32_t length; uint8_t data[kMessage]; };
    RingSlot *ring;
    uint32_t ringHead, ringCount, token, handle, rxRejected, rxOverflow;
    volatile uint32_t up, want, serving;
    uint32_t mode, toneMs, atten;
    OSSharedPtr<IOBufferMemoryDescriptor> control, outRing, inRing;
    ShengAudioControl *ctl;
    int16_t *out, *in;
    ArStream playback;
    ArStream capture;
    xueying_audio::DspState dsp;
    bool graphOpen, clockRevoted, running, hwMuted, tone, outputFault, outputBlocked;
    bool micReady, capturing, inputFault, inputBlocked;
    uint32_t micGraphMask, capInFlight;
    uint64_t capPos, capNext, capDone, inputProgress, inputRetry;
    bool wasSleeping;
    uint64_t first, next, done, stopAsked, outputProgress, outputRetry;
    uint32_t inFlight;
    int64_t baseLead;
    volatile uint32_t sleepRequested, sleepSeq, sleepAcked;
};

Audio *gAudioStorage;
#define gAudio (*gAudioStorage)

void wakeAudioLoop() {
    if (gAudioStorage && gAudio.lock) IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}

void dspState(void *, int up) {
    __atomic_store_n(&gAudio.up, up ? 1u : 0u, __ATOMIC_RELEASE);
    wakeAudioLoop();
}

void dspReceive(void *, const uint8_t *data, uint32_t length) {
    IOSimpleLockLock(gAudio.ringLock);
    if (!data || length < GPR_HEADER_BYTES || length > kMessage) {
        __atomic_fetch_add(&gAudio.rxRejected, 1u, __ATOMIC_RELAXED);
    } else if (gAudio.ring && gAudio.ringCount < kRing) {
        auto &slot = gAudio.ring[(gAudio.ringHead + gAudio.ringCount) % kRing];
        slot.length = length;
        memcpy(slot.data, data, length);
        gAudio.ringCount++;
    } else {
        __atomic_fetch_add(&gAudio.rxOverflow, 1u, __ATOMIC_RELAXED);
    }
    IOSimpleLockUnlock(gAudio.ringLock);
    wakeAudioLoop();
}

bool waitUp(uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (!__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE) && nowMs() < end) IOSleep(20);
    return __atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE) != 0;
}

bool nextAnswer(ArAnswer &a, uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (nowMs() < end) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ring && gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1u) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = static_cast<int32_t>(a.opcode);
            return true;
        }
        const uint64_t now = nowMs();
        if (now >= end) break;
        const uint32_t step = static_cast<uint32_t>((end - now) > 10 ? 10 : (end - now));
        IOLockLock(gAudio.lock);
        if (!gAudio.ringCount) {
            uint64_t deadline = 0;
            clock_interval_to_deadline(step, kMillisecondScale, &deadline);
            IOLockSleepDeadline(gAudio.lock, &gAudio.ringCount, deadline, THREAD_UNINT);
        }
        IOLockUnlock(gAudio.lock);
    }
    return false;
}

void handle(const ArAnswer &a);

bool nextServeAnswer(ArAnswer &a, uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (nowMs() < end) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ring && gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1u) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = static_cast<int32_t>(a.opcode);
            return true;
        }
        if (__atomic_load_n(&gAudio.sleepRequested, __ATOMIC_ACQUIRE)) return false;
        const uint64_t now = nowMs();
        if (now >= end) break;
        const uint32_t step = static_cast<uint32_t>((end - now) > 10 ? 10 : (end - now));
        IOLockLock(gAudio.lock);
        if (!gAudio.ringCount && !__atomic_load_n(&gAudio.sleepRequested, __ATOMIC_ACQUIRE)) {
            uint64_t deadline = 0;
            clock_interval_to_deadline(step, kMillisecondScale, &deadline);
            IOLockSleepDeadline(gAudio.lock, &gAudio.ringCount, deadline, THREAD_UNINT);
        }
        IOLockUnlock(gAudio.lock);
    }
    return false;
}

uint32_t nextToken() {
    if (gAudio.token == UINT32_MAX) return 0;
    return ++gAudio.token;
}

bool send(const uint8_t *packet, uint32_t length) {
    return length && gAudio.channel && sheng_adsp_send(gAudio.channel, packet, length) == 0;
}

bool exchange(uint32_t length, const uint8_t *packet, uint32_t opcode, ArAnswer &answer, bool *answered = nullptr) {
    if (answered) *answered = false;
    GprCommand expected;
    const uint32_t response = (opcode == AR_OP_MEM_MAP) ? AR_OP_MEM_MAP_DONE :
        (opcode == AR_OP_PRM_REQUEST) ? AR_OP_PRM_REQUEST_DONE :
        (opcode == AR_OP_PRM_RELEASE) ? AR_OP_PRM_RELEASE_DONE :
        (opcode == AR_OP_GET_CFG) ? AR_OP_GET_CFG_DONE : GPR_OP_BASIC_RESULT;
    if (!length || gpr_command_init(&expected, packet, length, response) != GprOk || !send(packet, length)) {
        native_audio_stats[1] = -61;
        return false;
    }
    const uint64_t end = nowMs() + 2000u;
    while (nowMs() < end) {
        const uint64_t now = nowMs();
        if (!nextAnswer(answer, static_cast<uint32_t>(end - now))) break;
        const int matched = ar_answer_matches(&expected, &answer);
        if (matched) {
            if (answered) *answered = true;
            native_audio_stats[1] = static_cast<int32_t>(answer.status);
            if (matched == GprMatchedBasic && answer.status) return false;
            if (opcode == AR_OP_MEM_MAP) {
                if (matched != GprMatchedResponse || !answer.handle) return false;
                native_audio_stats[3] = static_cast<int32_t>(answer.handle);
            }
            return answer.status == 0;
        }
        if (gAudio.serving && (answer.opcode == AR_OP_WRITE_DONE || answer.opcode == AR_OP_READ_DONE || answer.opcode == GPR_OP_BASIC_RESULT)) {
            native_audio_passed = native_audio_passed + 1;
            handle(answer);
        }
    }
    native_audio_stats[1] = -60;
    return false;
}

bool command(uint32_t length, const uint8_t *packet, uint32_t opcode) {
    ArAnswer answer;
    return exchange(length, packet, opcode, answer);
}

// --- SE6 GENI I2C helpers for 3x NXP TFA9873 B0 ---
void recoverSe6() {
    if (!gAudio.se6Map.va) return;
    gAudio.se6.io = {ioRd, ioWr, reinterpret_cast<void *>(gAudio.se6Map.va)};
    geni_i2c_recover(&gAudio.se6, [](unsigned us) { IODelay(us); });
    wr32(gAudio.se6Map.va, GENI_SE_IRQ_EN, rd32(gAudio.se6Map.va, GENI_SE_IRQ_EN) & ~GENI_SE_M_IRQ_EN);
}

bool tfaRead(uint8_t addr, uint8_t reg, uint16_t &val) {
    auto &g = gAudio.se6;
    g.address = addr;
    if (geni_i2c_start_read_bytes(&g, &reg, 1u, 2u)) {
        recoverSe6();
        native_audio_stats[13] = native_audio_stats[13] + 1;
        return false;
    }
    int rc = GeniPending;
    for (int phase = 0; rc == GeniPending && phase < 3; ++phase) {
        for (int i = 0; i < 600 && (rc = geni_i2c_poll(&g)) == GeniPending; ++i) IODelay(20);
        if (rc == GeniPending) rc = geni_i2c_timeout(&g);
    }
    if (rc != GeniDone) {
        recoverSe6();
        native_audio_stats[13] = native_audio_stats[13] + 1;
        return false;
    }
    val = tfa9873_be16_decode(g.rx);
    return true;
}

bool tfaWrite(uint8_t addr, uint8_t reg, uint16_t val) {
    auto &g = gAudio.se6;
    uint8_t bytes[3];
    tfa9873_be16_encode(reg, val, bytes);
    g.address = addr;
    if (geni_i2c_start_write_bytes(&g, bytes, 3u)) {
        recoverSe6();
        native_audio_stats[13] = native_audio_stats[13] + 1;
        return false;
    }
    int rc = GeniPending;
    for (int phase = 0; rc == GeniPending && phase < 3; ++phase) {
        for (int i = 0; i < 600 && (rc = geni_i2c_poll(&g)) == GeniPending; ++i) IODelay(20);
        if (rc == GeniPending) rc = geni_i2c_timeout(&g);
    }
    if (rc != GeniDone) {
        recoverSe6();
        native_audio_stats[13] = native_audio_stats[13] + 1;
        return false;
    }
    return true;
}

bool tfaRmw(uint8_t addr, uint8_t reg, uint16_t mask, uint16_t val) {
    uint16_t cur = 0;
    if (!tfaRead(addr, reg, cur)) return false;
    const uint16_t nxt = static_cast<uint16_t>((cur & ~mask) | (val & mask));
    return (nxt == cur) ? true : tfaWrite(addr, reg, nxt);
}

bool configureAmp(unsigned idx, bool powerOn) {
    const uint8_t a = kTfaAddrs[idx];
    const uint8_t slot = kTfaSlots[idx];
    if (!tfaWrite(a, TFA9873_REG_SYSCTRL, TFA9873_SYSCTRL_PWDN)) return false;
    for (unsigned w = 0; w < 25u; ++w) {
        uint16_t r14 = 0;
        if (tfaRead(a, TFA9873_REG_MANSTATE, r14) && tfa9873_is_pwdn(r14)) break;
        IOSleep(2);
    }
    /* Unlock Key 1 and Key 2 */
    if (!tfaWrite(a, TFA9873_REG_KEY_ACCESS, 0x5A6Bu)) return false;
    uint16_t fb = 0;
    if (!tfaRead(a, TFA9873_REG_KEY_SEED, fb)) return false;
    if (!tfaWrite(a, TFA9873_REG_KEY1, static_cast<uint16_t>(fb ^ 0x5Au))) return false;
    if (!tfaWrite(a, TFA9873_REG_KEY2, 0x005Au)) return false;

    for (const auto &w : kTfaOptimalWrites)
        if (!tfaWrite(a, w.reg, w.val)) return false;

    if (!tfaWrite(a, TFA9873_REG_TDM_CFG0, 0x40C7u)) return false;
    for (const auto &r : kTfaCalibRmw)
        if (!tfaRmw(a, r.reg, r.mask, r.val)) return false;
    if (!tfaWrite(a, TFA9873_REG_TDM_CFG3, 0x0001u)) return false;
    if (!tfaRmw(a, TFA9873_REG_TDM_SLOT, 0x00FFu, static_cast<uint16_t>(0x0030u | slot))) return false;

    /* Lock Key 2 and Key 1 */
    tfaWrite(a, TFA9873_REG_KEY2, 0x0000u);
    tfaWrite(a, TFA9873_REG_KEY1, 0x0000u);
    tfaWrite(a, TFA9873_REG_KEY_ACCESS, 0x0000u);

    if (!tfaWrite(a, TFA9873_REG_SYSRDY, 0x8004u)) return false;
    return tfaWrite(a, TFA9873_REG_SYSCTRL, powerOn ? TFA9873_SYSCTRL_ON_BOOST : TFA9873_SYSCTRL_PWDN);
}

void powerDownAmps() {
    for (unsigned i = 0; i < TFA9873_COUNT; ++i) {
        if (native_audio_stats[6] & (1 << i)) tfaWrite(kTfaAddrs[i], TFA9873_REG_SYSCTRL, TFA9873_SYSCTRL_PWDN);
    }
    native_audio_stats[7] = 0;
}

void waitAmpsLocked(uint32_t maxMs) {
    const uint64_t end = nowMs() + maxMs;
    int32_t locked = 0;
    const int32_t present = native_audio_stats[6];
    while (nowMs() < end) {
        locked = 0;
        for (unsigned i = 0; i < TFA9873_COUNT; ++i) {
            if (!(present & (1 << i))) continue;
            uint16_t r10 = 0, r11 = 0, r14 = 0;
            if (tfaRead(kTfaAddrs[i], TFA9873_REG_STAT0, r10) &&
                tfaRead(kTfaAddrs[i], TFA9873_REG_STAT1, r11) &&
                tfaRead(kTfaAddrs[i], TFA9873_REG_MANSTATE, r14)) {
                native_audio_amps[i][2] = (static_cast<uint32_t>(r10) << 16) | r11;
                native_audio_amps[i][3] = r14;
                if (tfa9873_is_locked(r10, r11, r14)) locked |= (1 << i);
            }
        }
        if (locked == present) break;
        IOSleep(2);
    }
    native_audio_stats[7] = locked;
}

bool powerUpAmps() {
    const int32_t present = native_audio_stats[6];
    if (!present) return false;
    bool ok = true;
    for (unsigned i = 0; i < TFA9873_COUNT; ++i) {
        if (!(present & (1 << i))) continue;
        uint16_t r10 = 0, r20 = 0, r22 = 0, r61 = 0;
        const bool needReinit = !tfaRead(kTfaAddrs[i], TFA9873_REG_STAT0, r10) ||
                                !tfaRead(kTfaAddrs[i], TFA9873_REG_TDM_CFG0, r20) ||
                                !tfaRead(kTfaAddrs[i], TFA9873_REG_TDM_CFG2, r22) ||
                                !tfaRead(kTfaAddrs[i], TFA9873_REG_IPM_CFG, r61) ||
                                tfa9873_needs_reinit(r10, r20, r22, r61);
        if (needReinit) {
            if (!configureAmp(i, true)) ok = false;
        } else {
            if (!tfaWrite(kTfaAddrs[i], TFA9873_REG_SYSCTRL, TFA9873_SYSCTRL_ON_BOOST)) ok = false;
        }
    }
    waitAmpsLocked(150u);
    return ok && (native_audio_stats[7] != 0);
}

// --- Bring-up stages ---
bool setupBuffer() {
    uint64_t pa = kLowBufferPa;
    PE_parse_boot_argn("audio-pa", &pa, sizeof pa);
    if ((pa & 0xfffULL) || pa + kBufferBytes > 0x100000000ULL ||
        !mapRegion(pa, kBufferBytes, gAudio.low, kIOMapWriteCombineCache)) return false;
    gAudio.bufferPa = pa;
    gAudio.dspAddr = pa | (1ULL << 32);
    gAudio.bufferVa = reinterpret_cast<uint8_t *>(gAudio.low.va);
    native_audio_pa = pa;
    memset(gAudio.bufferVa, 0, kBufferBytes);
    return true;
}

bool setupShared() {
    const IOOptionBits shared = static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
    const size_t page = PAGE_SIZE;
    auto roundPage = [=](size_t bytes) { return (bytes + page - 1u) & ~(page - 1u); };
    const size_t ctlBytes = roundPage(4096u);
    const size_t outBytes = roundPage(kRingFrames * kChannels * 2u);
    const size_t inBytes = roundPage(kRingFrames * SHENG_AUDIO_IN_CHANNELS * 2u);
    gAudio.control = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, ctlBytes, page), OSNoRetain);
    gAudio.outRing = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, outBytes, page), OSNoRetain);
    gAudio.inRing = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, inBytes, page), OSNoRetain);
    if (!gAudio.control || !gAudio.outRing || !gAudio.inRing) return false;
    gAudio.ctl = static_cast<ShengAudioControl *>(gAudio.control->getBytesNoCopy());
    gAudio.out = static_cast<int16_t *>(gAudio.outRing->getBytesNoCopy());
    gAudio.in = static_cast<int16_t *>(gAudio.inRing->getBytesNoCopy());
    memset(gAudio.ctl, 0, ctlBytes);
    memset(gAudio.out, 0, outBytes);
    memset(gAudio.in, 0, inBytes);
    mach_timebase_info_data_t tb;
    clock_timebase_info(&tb);
    ShengAudioControl *c = gAudio.ctl;
    c->rate = kRate;
    c->out_channels = kChannels;
    c->in_channels = SHENG_AUDIO_IN_CHANNELS;
    c->period_frames = kPeriodFrames;
    c->ring_frames = kRingFrames;
    c->lead_frames = kLeadFrames;
    c->in_lead_frames = 0;
    c->zero_period_frames = 8192u;
    c->ticks_per_frame_q32 = static_cast<uint64_t>(((__uint128_t)1000000000ULL * tb.denom << 32) / ((uint64_t)kRate * tb.numer));
    c->out_anchor_host = mach_absolute_time();
    c->in_anchor_host = c->out_anchor_host;
    c->volume_gain_q24 = 1u << 24;
    c->drift_min = 0x7fffffff;
    c->drift_max = -0x7fffffff;
    c->version = SHENG_AUDIO_VERSION;
    __atomic_store_n(&c->magic, SHENG_AUDIO_MAGIC, __ATOMIC_RELEASE);
    return true;
}

bool setupSmmu() {
    if (!mapRegion(kSmmuBase, TB_APPS_SMMU_SIZE, gAudio.smmu)) return false;
    struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
    AppsSmmuLock smmuGuard;
    if (!smmuGuard.ready()) return false;
    int32_t result = 0;
    for (unsigned i = 0; i < sizeof kStreams / sizeof *kStreams; ++i) {
        struct smmu_plan plan = smmu_plan_bypass(&io, kStreams[i], gAudio.bufferPa, kBufferBytes);
        const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
        if (!e) result |= (1 << i);
    }
    native_audio_stats[9] = result;
    return (result & 1) != 0;
}

bool setupPins() {
    auto pin = [](unsigned gpio) -> uintptr_t {
        if (gAudio.pinCount >= 10u || !mapRegion(kTlmmBase + static_cast<uint64_t>(gpio) * 0x1000ULL, 0x1000u, gAudio.pins[gAudio.pinCount]))
            return 0;
        return gAudio.pins[gAudio.pinCount++].va;
    };
    const uintptr_t sda = pin(TFA9873_GPIO_SDA);
    const uintptr_t scl = pin(TFA9873_GPIO_SCL);
    if (!sda || !scl) return false;
    wr32(sda, 0u, TFA9873_GPIO_SDA_CFG);
    wr32(scl, 0u, TFA9873_GPIO_SCL_CFG);

    uintptr_t resets[TFA9873_COUNT] = {};
    for (unsigned i = 0; i < TFA9873_COUNT; ++i) {
        resets[i] = pin(kTfaResetGpios[i]);
        if (!resets[i]) return false;
        wr32(resets[i], 4u, 2u);
        wr32(resets[i], 0u, 0x200u);
    }
    IOSleep(5);
    for (unsigned i = 0; i < TFA9873_COUNT; ++i) wr32(resets[i], 4u, 0u);

    for (unsigned g : kTfaTdmGpios) {
        const uintptr_t p = pin(g);
        if (!p) return false;
        wr32(p, 0u, TFA9873_GPIO_TDM_CFG);
    }
    IOSleep(5);
    return true;
}

bool setupClocks() {
    if (!sm8550_gcc_update32) return false;
    if (!mapRegion(kGccBase + 0x52000ULL, 0x1000u, gAudio.gccVote) ||
        !mapRegion(kGccBase + 0x18000ULL, 0x1000u, gAudio.gcc18) ||
        !mapRegion(kGccBase + 0x23000ULL, 0x1000u, gAudio.gcc23)) return false;
    auto *vote = reinterpret_cast<volatile uint32_t *>(gAudio.gccVote.va + (TFA9873_GCC_VOTE_REG & 0xfffu));
    if (!sm8550_gcc_update32(vote, 0u, TFA9873_GCC_VOTE_BITS)) return false;
    const uintptr_t halts[3] = {
        gAudio.gcc18.va + (TFA9873_HALT_S6 & 0xfffu),
        gAudio.gcc23.va + (TFA9873_HALT_M_AHB & 0xfffu),
        gAudio.gcc23.va + (TFA9873_HALT_CORE & 0xfffu),
    };
    for (unsigned t = 0; t < 200u; ++t) {
        const uint32_t busy = (rd32(halts[0], 0u) | rd32(halts[1], 0u) | rd32(halts[2], 0u)) & 0x80000000u;
        if (!busy) return true;
        IODelay(10);
    }
    return false;
}

bool setupSe6() {
    if (!mapRegion(TFA9873_SE6_PA, 0x4000u, gAudio.se6Map)) return false;
    const uintptr_t va = gAudio.se6Map.va;
    if (rd32(va, GENI_STATUS) & GENI_M_CMD_ACTIVE) recoverSe6();
    if (!(rd32(va, GENI_CLK_CFG) & 1u) || !rd32(va, GENI_SCL_COUNTERS)) {
        wr32(va, GENI_CLK_CFG, TFA9873_CLK_CFG_VAL);
        wr32(va, GENI_SCL_COUNTERS, TFA9873_SCL_COUNTERS);
    }
    GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(va)};
    uint32_t cfg = 0;
    if (geni_i2c_prepare(&gAudio.se6, &io, 0u, &cfg)) return false;
    wr32(va, GENI_SE_IRQ_EN, rd32(va, GENI_SE_IRQ_EN) & ~GENI_SE_M_IRQ_EN);
    native_audio_stats[10] = static_cast<int32_t>(cfg);
    return true;
}

bool setupAmps() {
    int32_t found = 0;
    for (unsigned i = 0; i < TFA9873_COUNT; ++i) {
        uint16_t rev = 0;
        native_audio_amps[i][0] = kTfaAddrs[i];
        if (tfaRead(kTfaAddrs[i], TFA9873_REG_REV, rev) && rev != 0u && rev != 0xFFFFu) {
            native_audio_amps[i][1] = rev;
            found |= (1 << i);
            tfaWrite(kTfaAddrs[i], TFA9873_REG_SYSCTRL, TFA9873_SYSCTRL_PWDN);
        }
    }
    native_audio_stats[6] = found;
    return found != 0;
}

bool dspReady() {
    GprSpfProbe probe;
    gpr_spf_init(&probe, kPort, 30u);
    uint8_t packet[GPR_HEADER_BYTES];
    for (;;) {
        const uint32_t n = gpr_spf_next(&probe, packet);
        if (!n) return false;
        if (!send(packet, n)) return false;
        const uint64_t end = nowMs() + 1000u;
        while (nowMs() < end) {
            uint8_t data[kMessage];
            uint32_t length = 0;
            IOSimpleLockLock(gAudio.ringLock);
            if (gAudio.ring && gAudio.ringCount) {
                auto &slot = gAudio.ring[gAudio.ringHead];
                length = slot.length;
                memcpy(data, slot.data, length);
                gAudio.ringHead = (gAudio.ringHead + 1u) % kRing;
                gAudio.ringCount--;
            }
            IOSimpleLockUnlock(gAudio.ringLock);
            if (length) {
                const int r = gpr_spf_receive(&probe, data, length);
                native_audio_stats[1] = static_cast<int32_t>(probe.last_status);
                if (r == SpfIsReady) return true;
                if (r == SpfNotReady || r == SpfError || r == SpfDone) break;
                continue;
            }
            IOSleep(10);
        }
        IOSleep(100);
    }
}

bool openGraphs() {
    uint8_t b[GPR_MAX_PACKET];
    if (!command(xar_prm_hw_vote(b, sizeof b, kPort, nextToken(), XAR_HW_LPASS_CORE, 1), b, AR_OP_PRM_REQUEST)) { fail(52); return false; }
    if (!command(xar_prm_clock_req(b, sizeof b, kPort, nextToken(), XAR_CLK_SEC_TDM_I, XAR_TDM_BCLK_HZ, 1u, 0u), b, AR_OP_PRM_REQUEST)) { fail(53); return false; }
    if (!command(xar_open_tdm_graph(b, sizeof b, kPort, nextToken()), b, AR_OP_GRAPH_OPEN)) { fail(54); return false; }
    gAudio.graphOpen = true;
    if (!command(xar_cfg_ep_media_fmt(b, sizeof b, kPort, nextToken()), b, AR_OP_SET_CFG) ||
        !command(xar_cfg_tdm_intf(b, sizeof b, kPort, nextToken()), b, AR_OP_SET_CFG) ||
        !command(xar_cfg_hw_ep_fmt(b, sizeof b, kPort, nextToken()), b, AR_OP_SET_CFG) ||
        !command(xar_cfg_frame_factor(b, sizeof b, kPort, nextToken()), b, AR_OP_SET_CFG) ||
        !command(xar_cfg_gain(b, sizeof b, kPort, nextToken(), 0x2000u), b, AR_OP_SET_CFG)) {
        fail(55);
        return false;
    }
    ArAnswer ans;
    if (!exchange(xar_mem_map(b, sizeof b, kPort, nextToken(), gAudio.dspAddr, kBufferBytes), b, AR_OP_MEM_MAP, ans)) {
        fail(56);
        return false;
    }
    gAudio.handle = ans.handle;
    return true;
}

// --- WCD9385 built-in microphone capture over TX SoundWire + AudioReach ---
void micStage(int s) { native_mic_stats[0] = s; }
void micFail(int s) { native_mic_stats[0] = -s; }

bool micRail() {
    constexpr size_t kDbSize = 0x20000u;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kDbSize));
    if (!db) return false;
    Region dbw, rsc;
    bool ok = mapRegion(0x81c60000ULL, kDbSize, dbw);
    if (ok) {
        for (size_t i = 0; i < kDbSize; i += 4u) {
            const uint32_t w = rd32(dbw.va, static_cast<uint32_t>(i));
            memcpy(db + i, &w, 4u);
        }
        QcomRpmhResource res = {};
        ok = (qcom_cmd_db_find(db, kDbSize, "ldob15", &res) == 0);
        if (ok) {
            native_mic_stats[2] = 1;
            ok = mapRegion(0x17a20000ULL, 0x10000ULL, rsc);
        }
        if (ok) {
            const QcomRscLayout layout = qcom_rsc_layout(rd32(rsc.va, 0u));
            AppsSmmuLock tcsOwner;
            auto send = [&](uint32_t address, uint32_t value) {
                QcomRpmhWrite writes[16];
                const unsigned n = qcom_rpmh_active_request(&layout, 2u, &address, &value, 1u, writes, 16u);
                for (unsigned i = 0; i < n; ++i) wr32(rsc.va, 0xd00u + writes[i].offset, writes[i].value);
                IOSleep(2);
                const unsigned m = qcom_rpmh_finish(&layout, 2u, writes, 16u);
                for (unsigned i = 0; i < m; ++i) wr32(rsc.va, 0xd00u + writes[i].offset, writes[i].value);
            };
            send(res.address + 8u, 7u);    // HPM
            send(res.address, 1800u);      // 1.8 V
            send(res.address + 4u, 1u);    // enable
            native_mic_stats[2] = 3;
        }
    }
    IOFreeData(db, kDbSize);
    return ok;
}

bool micPrm() {
    uint8_t b[GPR_MAX_PACKET];
    uint32_t statuses = 0u;
    auto run = [&](uint32_t n) -> uint32_t {
        native_mic_stats[1] = -1;
        const bool done = command(n, b, AR_OP_PRM_REQUEST);
        if (done) return 0u;
        const int32_t st = native_audio_stats[1];
        if (st == -60) return 0xffu;
        const uint32_t lo = static_cast<uint32_t>(st) & 0xffu;
        return lo ? lo : 0xfeu;
    };
    statuses |= run(xar_prm_hw_vote(b, sizeof b, AR_PRM_IID, nextToken(), XAR_HW_LPASS_CORE, 1));
    statuses |= run(xar_prm_hw_vote(b, sizeof b, AR_PRM_IID, nextToken(), XAR_HW_DCODEC, 1)) << 8;
    static const struct { uint32_t hz, attr; } kClks[3] = {
        {19200000u, 1u}, {9600000u, 1u}, {19200000u, 0u},
    };
    uint32_t taken = 0u, clk = 0u;
    for (unsigned i = 0; i < 3u && !taken; ++i) {
        clk = run(xar_prm_clock_req(b, sizeof b, AR_PRM_IID, nextToken(), XAR_CLK_TX_CORE_MCLK, kClks[i].hz, kClks[i].attr, 0u));
        if (!clk) taken = i + 1u;
    }
    statuses |= (clk << 16) | (taken << 24);
    native_mic_stats[1] = static_cast<int32_t>(statuses);
    return (statuses & 0xffffu) == 0u;
}

uint32_t swrPack(uint8_t data, uint8_t dev, uint8_t id, uint16_t reg) {
    return reg | (static_cast<uint32_t>(id) << 16) | (static_cast<uint32_t>(dev) << 20) | (static_cast<uint32_t>(data) << 24);
}
uint8_t swrNextId() {
    gAudio.swrId = (gAudio.swrId < 14u) ? static_cast<uint8_t>(gAudio.swrId + 1u) : 0u;
    return gAudio.swrId;
}
bool swrWrite(uint8_t dev, uint16_t reg, uint8_t value) {
    for (unsigned i = 0; i < 100u && ((rd32(gAudio.swrMap.va, 0x5050u) >> 8) & 0x1fu) >= 8u; ++i) IODelay(50);
    wr32(gAudio.swrMap.va, 0x5020u, swrPack(value, dev, swrNextId(), reg));
    return true;
}
bool swrRead(uint8_t dev, uint16_t reg, uint8_t *value) {
    const uint8_t id = swrNextId();
    wr32(gAudio.swrMap.va, 0x5024u, swrPack(1u, dev, id, reg));
    for (unsigned i = 0; i < 200u; ++i) {
        if ((rd32(gAudio.swrMap.va, 0x5050u) >> 16) & 0x1fu) {
            const uint32_t v = rd32(gAudio.swrMap.va, 0x5040u);
            if (((v >> 8) & 0xfu) == id) { *value = static_cast<uint8_t>(v); return true; }
            wr32(gAudio.swrMap.va, 0x308u, 1u);
            break;
        }
        IODelay(50);
    }
    native_mic_stats[14] = native_mic_stats[14] + 1;
    return false;
}
bool swrUpdate(uint8_t dev, uint16_t reg, uint8_t mask, uint8_t value) {
    uint8_t v = 0;
    if (!swrRead(dev, reg, &v)) return false;
    return swrWrite(dev, reg, static_cast<uint8_t>((v & ~mask) | (value & mask)));
}

void capStage(int s) { native_mic_capture[0] = s; }

bool closeMicGraphs(bool mic, bool cap, bool stop) {
    uint8_t b[GPR_MAX_PACKET];
    ar_stream_retire(&gAudio.capture);
    bool ok = true;
    const uint32_t ops[2] = {AR_OP_GRAPH_STOP, AR_OP_GRAPH_CLOSE};
    for (uint32_t op : ops) {
        if (op == AR_OP_GRAPH_STOP && !stop) continue;
        for (uint32_t sg : kMicDown) {
            if ((sg == XAR_SG_MIC && !mic) || (sg == XAR_SG_CAPTURE && !cap)) continue;
            if (!command(xar_mic_graph_cmd(b, sizeof b, kPort, nextToken(), op, sg), b, op)) ok = false;
            else if (op == AR_OP_GRAPH_CLOSE) gAudio.micGraphMask &= ~(sg == XAR_SG_MIC ? 1u : 2u);
        }
    }
    if (!ok) { gAudio.capture.poisoned = 1; gAudio.inputBlocked = true; }
    gAudio.micReady = false;
    return ok;
}

bool openMicGraphs() {
    if (!gAudio.up || !gAudio.handle || gAudio.inputBlocked) return false;
    uint8_t b[GPR_MAX_PACKET];
    bool mic = false, cap = false, prepared = false;
    auto run = [&]() -> bool {
        mic = true;
        gAudio.micGraphMask |= 1u;
        if (!command(xar_open_mic_device(b, sizeof b, kPort, nextToken()), b, AR_OP_GRAPH_OPEN)) { capStage(-6); return false; }
        if (!command(xar_config_mic_device(b, sizeof b, kPort, nextToken(), kRate, 16u, 1u, 1u), b, AR_OP_SET_CFG)) { capStage(-7); return false; }
        cap = true;
        gAudio.micGraphMask |= 2u;
        if (!command(xar_open_capture_stream(b, sizeof b, kPort, nextToken()), b, AR_OP_GRAPH_OPEN)) { capStage(-8); return false; }
        if (!command(xar_config_capture_stream(b, sizeof b, kPort, nextToken(), kRate, 16u, 1u), b, AR_OP_SET_CFG)) { capStage(-9); return false; }
        prepared = true;
        for (uint32_t sg : kMicUp)
            if (!command(xar_mic_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_PREPARE, sg), b, AR_OP_GRAPH_PREPARE)) { capStage(-10); return false; }
        for (uint32_t sg : kMicUp)
            if (!command(xar_mic_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_START, sg), b, AR_OP_GRAPH_START)) { capStage(-11); return false; }
        return true;
    };
    if (run()) return true;
    closeMicGraphs(mic, cap, prepared);
    return false;
}

bool micStream(uint8_t dev, uintptr_t tx, uintptr_t m) {
    capStage(1);
    bool ok = swrUpdate(dev, 0x3103u, 0x0eu, 0x0eu) && swrUpdate(dev, 0x3103u, 0x80u, 0x80u);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x3103u, 0x40u, 0x40u);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x312au, 0x10u, 0u) && swrUpdate(dev, 0x3029u, 0xf0u, 0x80u) &&
         swrUpdate(dev, 0x3001u, 0x80u, 0x80u) && swrUpdate(dev, 0x3001u, 0x40u, 0x40u);
    IOSleep(10);
    ok = ok && swrUpdate(dev, 0x3001u, 0x40u, 0u) && swrUpdate(dev, 0x345bu, 0x02u, 0x02u) &&
         swrUpdate(dev, 0x31e1u, 0xffu, 0x14u) && swrUpdate(dev, 0x31dfu, 0x1fu, 0x08u);
    static const uint8_t fb[5] = {0x55u, 0x44u, 0x11u, 0u, 0u};
    for (unsigned i = 0; i < 5u && ok; ++i) ok = swrWrite(dev, static_cast<uint16_t>(0x34d0u + i), fb[i]);
    const uint16_t zregs[4] = {0x306bu, 0x306eu, 0x3071u, 0x3074u};
    for (uint16_t r : zregs) ok = ok && swrUpdate(dev, r, 0xe0u, 0xe0u);
    ok = ok && swrUpdate(dev, 0x308fu, 0x01u, 0u);
    if (!ok) { capStage(-1); return false; }

    capStage(2);
    // MICBIAS3 2.75 V -> AMIC3 -> ADC2 (gain 18).
    ok = swrUpdate(dev, 0x3025u, 0x3fu, 0x23u) && swrUpdate(dev, 0x3409u, 0xf0u, 0xf0u) &&
         swrUpdate(dev, 0x3408u, 0x10u, 0x10u) && swrUpdate(dev, 0x3417u, 0x01u, 0x01u) &&
         swrUpdate(dev, 0x3025u, 0xc0u, 0x40u) && swrUpdate(dev, 0x3127u, 0x80u, 0x80u) &&
         swrUpdate(dev, 0x3408u, 0x18u, 0x18u) && swrUpdate(dev, 0x3457u, 0x03u, 0x02u) &&
         swrUpdate(dev, 0x300fu, 0x20u, 0x20u) && swrUpdate(dev, 0x3410u, 0xf0u, 0x30u) &&
         swrUpdate(dev, 0x3409u, 0x20u, 0x20u) && swrUpdate(dev, 0x300fu, 0x20u, 0u) &&
         swrUpdate(dev, 0x300fu, 0x1fu, 18u);
    if (!ok) { capStage(-2); return false; }

    capStage(3);
    // Slave DP1 ch2 (both banks) + master DP2 (both banks).
    for (uint16_t bank = 0; bank <= 0x10u && ok; bank = static_cast<uint16_t>(bank + 0x10u)) {
        ok = swrWrite(dev, static_cast<uint16_t>(0x122u + bank), 1u) &&
             swrWrite(dev, static_cast<uint16_t>(0x123u + bank), 0u) &&
             swrWrite(dev, static_cast<uint16_t>(0x124u + bank), 0u) &&
             swrWrite(dev, static_cast<uint16_t>(0x125u + bank), 0u) &&
             swrWrite(dev, static_cast<uint16_t>(0x126u + bank), 0xffu) &&
             swrWrite(dev, static_cast<uint16_t>(0x128u + bank), 2u);
    }
    ok = ok && swrWrite(dev, 0x102u, 0u) && swrWrite(dev, 0x103u, 0u) && swrWrite(dev, 0x105u, 0x02u);
    for (uint16_t bank = 0; bank <= 0x10u && ok; bank = static_cast<uint16_t>(bank + 0x10u))
        ok = swrWrite(dev, static_cast<uint16_t>(0x120u + bank), 0x02u);
    if (!ok) { capStage(-3); return false; }
    for (uint32_t bank = 0; bank < 2u; ++bank) {
        wr32(m, 0x1224u + 0x40u * bank, 0x01u | (0x02u << 24));
        wr32(m, 0x1228u + 0x40u * bank, 0x02u);
        wr32(m, 0x1234u + 0x40u * bank, 0xf0u);
    }
    wr32(m, 0x122cu, 0u);

    capStage(4);
    // TX macro decimator 0: SWR_MIC1, 48 kHz, 150 Hz HPF, clock on, muted while analog settles.
    wr32(tx, 0x100u, (rd32(tx, 0x100u) & ~0xfu) | 2u);
    wr32(tx, 0x104u, (rd32(tx, 0x104u) & ~3u) | 1u);
    wr32(tx, 0x404u, (rd32(tx, 0x404u) & ~((3u << 5) | (3u << 1))) | (2u << 5));
    wr32(tx, 0x400u, (rd32(tx, 0x400u) & ~0x3fu) | 4u | 0x10u);
    wr32(tx, 0x400u, rd32(tx, 0x400u) | 0x20u);

    capStage(5);
    if (!openMicGraphs()) return false;
    capStage(6);
    IOSleep(300);
    wr32(tx, 0x400u, rd32(tx, 0x400u) & ~0x10u);

    // Quick 20-period (200 ms) probe capture to verify live DMA and report peak/mean/nonzero.
    uint8_t b[GPR_MAX_PACKET];
    uint64_t sum = 0, samples = 0;
    int32_t peak = 0, nonzero = 0;
    uint32_t asked = 0, back = 0;
    if (!ar_stream_begin(&gAudio.capture, gAudio.dspAddr + kCapOffset, kCapBytes, kCapSlots,
                         gAudio.handle, kPort, XAR_IID_CAP_SHMEM, 1)) {
        capStage(-12);
        closeMicGraphs(true, true, true);
        return false;
    }
    auto ask = [&]() -> bool {
        uint32_t slot = 0;
        const uint32_t tok = nextToken();
        if (!tok || !ar_stream_reserve(&gAudio.capture, tok, &slot)) return false;
        if (!send(b, xar_read(b, sizeof b, kPort, tok, gAudio.capture.base + slot * kCapBytes, gAudio.handle, kCapBytes))) {
            ar_stream_cancel(&gAudio.capture, slot);
            return false;
        }
        ++asked;
        native_mic_capture[2] = static_cast<int32_t>(asked);
        return true;
    };
    for (uint32_t n = 0; n < kCapInFlightMax; ++n) {
        if (!ask()) { capStage(-12); break; }
    }
    const uint64_t deadline = nowMs() + 2000u;
    while (native_mic_capture[0] > 0 && back < 20u && nowMs() < deadline) {
        ArAnswer a;
        if (!nextAnswer(a, 500u)) { capStage(-12); break; }
        uint32_t slot = 0;
        const int result = ar_stream_complete(&gAudio.capture, &a, &slot);
        if (!result) {
            if (ar_stream_error(&gAudio.capture, &a)) {
                native_mic_capture[1] = static_cast<int32_t>(a.status);
                capStage(-12);
                break;
            }
            continue;
        }
        native_mic_capture[1] = static_cast<int32_t>(a.status);
        if (result < 0) { capStage(-12); break; }
        __asm__ volatile("dsb sy" ::: "memory");
        const int16_t *p = reinterpret_cast<const int16_t *>(gAudio.bufferVa + kCapOffset + slot * kCapBytes + a.offset);
        const uint32_t count = a.data_bytes / 2u;
        for (uint32_t i = 0; i < count; ++i) {
            const int32_t v = (p[i] < 0) ? -p[i] : p[i];
            sum += static_cast<uint32_t>(v);
            ++samples;
            if (v > peak) peak = v;
            if (v) ++nonzero;
        }
        ++back;
        native_mic_capture[3] = static_cast<int32_t>(back);
        native_mic_capture[4] = native_mic_capture[4] + static_cast<int32_t>(a.data_bytes);
        native_mic_capture[5] = peak;
        native_mic_capture[6] = samples ? static_cast<int32_t>(sum / samples) : 0;
        native_mic_capture[7] = nonzero;
        if (asked < 20u && !ask()) { capStage(-12); break; }
    }
    if (back != 20u) capStage(-12);
    ar_stream_retire(&gAudio.capture);
    for (uint32_t sg : kMicDown) {
        if (!command(xar_mic_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_STOP, sg), b, AR_OP_GRAPH_STOP)) {
            gAudio.capture.poisoned = 1;
            gAudio.inputBlocked = true;
            capStage(-13);
        }
    }
    if (native_mic_capture[0] > 0) capStage(7);
    else closeMicGraphs(true, true, false);
    gAudio.micReady = (native_mic_capture[0] == 7);
    if (gAudio.micReady && gAudio.ctl) gAudio.ctl->in_lead_frames = kInLeadFrames;
    return gAudio.micReady;
}

bool micBringUp() {
    const uint64_t t0 = nowMs();
    micStage(1);
    if (!micRail()) { micFail(1); IOLog("xueying-mic: rail fail\n"); return false; }
    Region reset;
    if (!mapRegion(kTlmmBase + tb_tlmm_ctl(kWcdResetPin), 0x1000ULL, reset)) { micFail(2); return false; }
    wr32(reset.va, 4u, 0u);
    wr32(reset.va, 0u, (1u << 9) | (7u << 6)); // GPIO, output, 16 mA
    IOSleep(20);
    wr32(reset.va, 4u, 1u << 1);
    IOSleep(20);
    micStage(3);
    if (!micPrm()) {
        micFail(3);
        IOLog("xueying-mic: prm fail st=0x%x\n", static_cast<unsigned>(native_mic_stats[1]));
        return false;
    }
    micStage(4);
    Region lpi, slew;
    if (!mapRegion(kLpassTlmm, 0xf000ULL, lpi) || !mapRegion(kLpassSlew & ~0xfffULL, 0x1000ULL, slew)) {
        micFail(4);
        return false;
    }
    static const struct { unsigned pin, shift; uint32_t pull; } kPins[4] = {
        {0u, 0u, 0u}, {1u, 2u, 2u}, {2u, 4u, 2u}, {14u, 6u, 2u},
    };
    uint32_t sv = rd32(slew.va, static_cast<uint32_t>(kLpassSlew & 0xfffULL));
    for (const auto &p : kPins) {
        wr32(lpi.va, p.pin * 0x1000u, (1u << 2) | p.pull);
        sv = (sv & ~(3u << p.shift)) | (1u << p.shift);
    }
    wr32(slew.va, static_cast<uint32_t>(kLpassSlew & 0xfffULL), sv);
    micStage(5);
    if (!mapRegion(kVaMacro, 0x1000ULL, gAudio.vaMacroMap) || !mapRegion(kTxMacro, 0x1000ULL, gAudio.txMacroMap)) {
        micFail(5);
        return false;
    }
    const uintptr_t va = gAudio.vaMacroMap.va, tx = gAudio.txMacroMap.va;
    wr32(va, 0x0u, rd32(va, 0x0u) | 1u);
    wr32(va, 0x4u, rd32(va, 0x4u) | 3u);
    wr32(va, 0x4u, (rd32(va, 0x4u) & ~2u) | 1u);
    wr32(va, 0x80u, rd32(va, 0x80u) | 2u);
    for (uint32_t r = 0xd0u; r <= 0xd8u; r += 4u) wr32(va, r, (rd32(va, r) & ~0xeeu) | 0xccu);
    wr32(va, 0x8u, rd32(va, 0x8u) | 2u);
    wr32(va, 0x8u, rd32(va, 0x8u) | 1u);
    wr32(va, 0x8u, rd32(va, 0x8u) & ~2u);
    wr32(tx, 0x90u, rd32(tx, 0x90u) | 1u);
    wr32(tx, 0x0u, rd32(tx, 0x0u) | 1u);
    wr32(tx, 0x4u, rd32(tx, 0x4u) | 1u);
    wr32(tx, 0x8u, rd32(tx, 0x8u) | 2u);
    wr32(tx, 0x8u, rd32(tx, 0x8u) | 1u);
    wr32(tx, 0x8u, rd32(tx, 0x8u) & ~2u);
    native_mic_stats[10] = static_cast<int32_t>(rd32(tx, 0x0u));
    native_mic_stats[11] = static_cast<int32_t>(rd32(va, 0x0u));
    micStage(6);
    if (!mapRegion(kSwrTx, 0x10000ULL, gAudio.swrMap)) { micFail(6); return false; }
    const uintptr_t m = gAudio.swrMap.va;
    native_mic_stats[3] = static_cast<int32_t>(rd32(m, 0x00u));
    if ((rd32(m, 0x00u) >> 24) != 2u) {
        micFail(7);
        IOLog("xueying-mic: bad swr ver 0x%x\n", static_cast<unsigned>(native_mic_stats[3]));
        return false;
    }
    wr32(m, 0x008u, 1u);
    IOSleep(1);
    wr32(m, 0x101cu, (1u << 3) | 7u);
    wr32(m, 0x500u, 1u);
    wr32(m, 0x1048u, (rd32(m, 0x1048u) & ~(0x1fu << 17)) | (0x1fu << 17));
    wr32(m, 0x018u, 1u);
    wr32(m, 0x5060u, 1u);
    wr32(m, 0x314u, 7u | (1u << 31));
    wr32(m, 0x004u, 1u);
    wr32(m, 0x004u, 2u);
    wr32(m, 0x5008u, 0xffffffffu);
    wr32(m, 0x5004u, 0x1ffffu);
    wr32(m, 0x004u, 3u);
    for (unsigned i = 0; i < 500u && !(rd32(m, 0x5064u) & 1u); ++i) IOSleep(1);
    {
        const uint32_t txr[4] = {0x0u, 0x4u, 0x8u, 0x90u}, var[3] = {0x0u, 0x8u, 0x80u}, mr[7] = {0x4u, 0x18u, 0x1044u, 0x104cu, 0x5060u, 0x5064u, 0x5000u};
        unsigned k = 0;
        for (uint32_t r : txr) native_mic_regs[k++] = rd32(tx, r);
        for (uint32_t r : var) native_mic_regs[k++] = rd32(va, r);
        for (uint32_t r : mr) native_mic_regs[k++] = rd32(m, r);
        native_mic_regs[k++] = rd32(lpi.va, 0u);
        native_mic_regs[k++] = rd32(slew.va, static_cast<uint32_t>(kLpassSlew & 0xfffULL));
    }
    native_mic_stats[4] = static_cast<int32_t>(rd32(m, 0x5064u));
    native_mic_stats[13] = static_cast<int32_t>(rd32(m, 0x100u));
    micStage(7);
    uint32_t slaves = 0u;
    for (unsigned i = 0; i < 200u && !((slaves = rd32(m, 0x1090u)) & 0x3fffcu); ++i) IOSleep(5);
    native_mic_stats[5] = static_cast<int32_t>(slaves);
    native_mic_stats[12] = static_cast<int32_t>(rd32(m, 0x5000u));
    native_mic_stats[6] = static_cast<int32_t>(rd32(m, 0x538u));
    native_mic_stats[7] = static_cast<int32_t>(rd32(m, 0x53cu));
    if (!(slaves & 0x3fffcu)) {
        micFail(8);
        IOLog("xueying-mic: no swr slave (1090=0x%x 5000=0x%x 5064=0x%x)\n",
              slaves, static_cast<unsigned>(native_mic_stats[12]), static_cast<unsigned>(native_mic_stats[4]));
        return false;
    }
    unsigned dev = 1u;
    while (dev < 11u && ((slaves >> (2u * dev)) & 3u) == 0u) ++dev;
    micStage(8);
    uint8_t efuse = 0, id0 = 0, id1 = 0;
    if (swrRead(static_cast<uint8_t>(dev), 0x34b0u, &efuse)) native_mic_stats[8] = efuse;
    if (swrRead(static_cast<uint8_t>(dev), 0x50u, &id0) && swrRead(static_cast<uint8_t>(dev), 0x51u, &id1))
        native_mic_stats[9] = id0 | (id1 << 8);
    native_mic_stats[15] = static_cast<int32_t>(nowMs() - t0);
    micStage(9);
    const bool ok = micStream(static_cast<uint8_t>(dev), tx, m);
    IOLog("xueying-mic: %s dev=%u id=0x%x cap=%d peak=%d mean=%d nz=%d\n",
          ok ? "ready" : "fail", dev, static_cast<unsigned>(native_mic_stats[9]),
          native_mic_capture[0], native_mic_capture[5], native_mic_capture[6], native_mic_capture[7]);
    return ok;
}

bool askCapture() {
    uint8_t b[GPR_MAX_PACKET];
    uint32_t slot = 0;
    const uint32_t tok = nextToken();
    if (!tok || !ar_stream_reserve(&gAudio.capture, tok, &slot)) return false;
    if (!send(b, xar_read(b, sizeof b, kPort, tok, gAudio.capture.base + slot * kCapBytes, gAudio.handle, kCapBytes))) {
        ar_stream_cancel(&gAudio.capture, slot);
        gAudio.inputFault = true;
        return false;
    }
    gAudio.capInFlight++;
    return true;
}

void stopInput();
uint64_t framesNow();
void startInput() {
    if (gAudio.capturing || !gAudio.micReady || gAudio.inputBlocked || !gAudio.up || nowMs() < gAudio.inputRetry) return;
    uint8_t b[GPR_MAX_PACKET];
    gAudio.capturing = true;
    for (uint32_t sg : kMicUp)
        if (!command(xar_mic_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_PREPARE, sg), b, AR_OP_GRAPH_PREPARE)) { stopInput(); return; }
    for (uint32_t sg : kMicUp)
        if (!command(xar_mic_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_START, sg), b, AR_OP_GRAPH_START)) { stopInput(); return; }
    ShengAudioControl *c = gAudio.ctl;
    gAudio.capPos = framesNow();
    c->in_written = gAudio.capPos;
    c->in_frames = 0;
    memset(gAudio.in, 0, kRingFrames * 2u);
    gAudio.capNext = gAudio.capDone = 0;
    gAudio.capInFlight = 0;
    gAudio.inputFault = false;
    gAudio.inputProgress = nowMs();
    if (!ar_stream_begin(&gAudio.capture, gAudio.dspAddr + kCapOffset, kCapBytes, kCapSlots,
                         gAudio.handle, kPort, XAR_IID_CAP_SHMEM, 1)) { stopInput(); return; }
    while (gAudio.capInFlight < kCapInFlightMax && askCapture()) gAudio.capNext++;
    if (gAudio.capInFlight != kCapInFlightMax) { stopInput(); return; }
    __atomic_or_fetch(&c->state, ShengAudioInputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 8);
}

void stopInput() {
    if (!gAudio.capturing) return;
    gAudio.capturing = false;
    ar_stream_retire(&gAudio.capture);
    gAudio.capInFlight = 0;
    uint8_t b[GPR_MAX_PACKET];
    bool stopped = true;
    for (uint32_t sg : kMicDown)
        if (!command(xar_mic_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_STOP, sg), b, AR_OP_GRAPH_STOP)) stopped = false;
    if (!stopped) {
        gAudio.capture.poisoned = 1;
        gAudio.inputBlocked = true;
        gAudio.micReady = false;
        __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioInputReady, __ATOMIC_ACQ_REL);
    }
    gAudio.inputFault = false;
    gAudio.inputRetry = nowMs() + 1000u;
    __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioInputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 24);
}

void captured(const ArAnswer &a, uint32_t slot) {
    if (gAudio.capInFlight) gAudio.capInFlight--;
    __asm__ volatile("dsb sy" ::: "memory");
    const int16_t *src = reinterpret_cast<const int16_t *>(gAudio.bufferVa + kCapOffset + slot * kCapBytes + a.offset);
    const uint32_t count = a.data_bytes / 2u;
    const uint64_t t = gAudio.capPos;
    for (uint32_t i = 0; i < count; ++i) gAudio.in[(t + i) % kRingFrames] = src[i];
    gAudio.capPos = t + count;
    gAudio.ctl->in_written = gAudio.capPos;
    gAudio.capDone++;
    gAudio.ctl->in_frames = gAudio.ctl->in_frames + count;
    native_mic_capture[3] = native_mic_capture[3] + 1;
    if (gAudio.capturing && !gAudio.inputFault) {
        while (gAudio.capInFlight < kCapInFlightMax && askCapture()) gAudio.capNext++;
    }
}

uint64_t framesNow() {
    const uint64_t now = mach_absolute_time(), anchor = gAudio.ctl->out_anchor_host;
    return now > anchor ? static_cast<uint64_t>(((__uint128_t)(now - anchor) << 32) / gAudio.ctl->ticks_per_frame_q32) : 0;
}

void syncPlayback() {
    const uint64_t now = framesNow();
    const uint64_t played = gAudio.done - gAudio.first;
    const uint64_t settle = 25u; /* ~50 ms at 2 ms/period */
    const int64_t lead = static_cast<int64_t>(gAudio.next * kPeriodFrames) - static_cast<int64_t>(now);
    if (played < settle) return;
    if (played == settle) {
        gAudio.baseLead = lead;
        native_audio_sync[4] = static_cast<int32_t>(lead);
        gAudio.ctl->base_lead = static_cast<int32_t>(lead);
        return;
    }
    const int64_t drift = lead - gAudio.baseLead;
    if (drift < native_audio_sync[1]) { native_audio_sync[1] = static_cast<int32_t>(drift); gAudio.ctl->drift_min = static_cast<int32_t>(drift); }
    if (drift > native_audio_sync[2]) { native_audio_sync[2] = static_cast<int32_t>(drift); gAudio.ctl->drift_max = static_cast<int32_t>(drift); }
    constexpr int64_t kLimit = 384; /* 8 ms */
    if (drift > kLimit || drift < -kLimit) {
        gAudio.next = static_cast<uint64_t>(static_cast<int64_t>(now) + gAudio.baseLead + kPeriodFrames / 2) / kPeriodFrames;
        native_audio_sync[0] = native_audio_sync[0] + 1;
        gAudio.ctl->play_resyncs = gAudio.ctl->play_resyncs + 1;
    }
}

bool submitRawPeriod(const xueying_audio::Period &period) {
    uint8_t b[GPR_MAX_PACKET];
    uint32_t slot = 0;
    const uint32_t tok = nextToken();
    if (!tok || !ar_stream_reserve(&gAudio.playback, tok, &slot)) return false;
    uint8_t *dst = gAudio.bufferVa + slot * kPeriodBytes;
    memcpy(dst, &period, kPeriodBytes);
    cacheClean(dst, kPeriodBytes);
    if (!send(b, xar_write(b, sizeof b, kPort, tok, gAudio.dspAddr + slot * kPeriodBytes, gAudio.handle, kPeriodBytes))) {
        ar_stream_cancel(&gAudio.playback, slot);
        gAudio.outputFault = true;
        return false;
    }
    native_audio_stats[4] = native_audio_stats[4] + 1;
    gAudio.ctl->periods_sent = gAudio.ctl->periods_sent + 1;
    gAudio.inFlight++;
    return true;
}

bool submit(uint64_t n) {
    xueying_audio::Period period;
    const uint32_t start = static_cast<uint32_t>((n * kPeriodFrames) % kRingFrames);
    const bool muted = (gAudio.ctl && (__atomic_load_n(&gAudio.ctl->state, __ATOMIC_ACQUIRE) & kAudioOutputMuted) != 0u);
    xueying_audio::processS16ToPeriod(gAudio.dsp, period, gAudio.out, kRingFrames, start, muted);
    if (!gAudio.tone) {
        const uint32_t head = (kRingFrames - start < kPeriodFrames) ? (kRingFrames - start) : kPeriodFrames;
        memset(gAudio.out + start * kChannels, 0, head * kChannels * 2u);
        if (head < kPeriodFrames) memset(gAudio.out, 0, (kPeriodFrames - head) * kChannels * 2u);
        __atomic_store_n(&gAudio.ctl->out_consumed, (n + 1u) * kPeriodFrames, __ATOMIC_RELEASE);
    }
    return submitRawPeriod(period);
}

void stopOutput();
void startOutput() {
    if (gAudio.running || gAudio.outputBlocked || !gAudio.graphOpen || !gAudio.up || nowMs() < gAudio.outputRetry) return;
    uint8_t b[GPR_MAX_PACKET];
    if (!command(xar_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_PREPARE, 0), b, AR_OP_GRAPH_PREPARE) ||
        !command(xar_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_START, 0), b, AR_OP_GRAPH_START)) {
        gAudio.outputRetry = nowMs() + 1000u;
        return;
    }
    if (!gAudio.clockRevoted) {
        /* Proven OpenAudio sequence: re-vote PRM clock 0x202 @ 6.144 MHz with TDM_SINK active. */
        command(xar_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_STOP, 1), b, AR_OP_GRAPH_STOP);
        command(xar_prm_clock_rel(b, sizeof b, kPort, nextToken(), XAR_CLK_SEC_TDM_E), b, AR_OP_PRM_RELEASE);
        command(xar_prm_clock_rel(b, sizeof b, kPort, nextToken(), XAR_CLK_SEC_TDM_I), b, AR_OP_PRM_RELEASE);
        command(xar_prm_clock_req(b, sizeof b, kPort, nextToken(), XAR_CLK_SEC_TDM_I, XAR_TDM_BCLK_HZ, 1u, 0u), b, AR_OP_PRM_REQUEST);
        if (!command(xar_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_PREPARE, 0), b, AR_OP_GRAPH_PREPARE) ||
            !command(xar_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_START, 0), b, AR_OP_GRAPH_START)) {
            gAudio.outputRetry = nowMs() + 1000u;
            return;
        }
        gAudio.clockRevoted = true;
    }
    const bool wantMuted = (gAudio.ctl && (__atomic_load_n(&gAudio.ctl->state, __ATOMIC_ACQUIRE) & kAudioOutputMuted) != 0u);
    if (!wantMuted) powerUpAmps();
    if (!gAudio.tone) memset(gAudio.out, 0, kRingFrames * kChannels * 2u);
    gAudio.dsp = {};
    gAudio.dsp.fadeInRem = kPeriodFrames;
    gAudio.next = gAudio.done = gAudio.first = (framesNow() + kPeriodFrames - 1u) / kPeriodFrames;
    gAudio.ctl->out_frames = 0;
    __atomic_store_n(&gAudio.ctl->out_consumed, gAudio.first * kPeriodFrames, __ATOMIC_RELEASE);
    gAudio.inFlight = 0;
    gAudio.running = true;
    gAudio.hwMuted = wantMuted;
    gAudio.outputFault = false;
    gAudio.outputProgress = nowMs();
    if (!ar_stream_begin(&gAudio.playback, gAudio.dspAddr, kPeriodBytes, kSlots, gAudio.handle, kPort, XAR_M_EP, 0)) {
        gAudio.outputFault = true;
        stopOutput();
        return;
    }
    while (gAudio.inFlight < kInFlightMax && submit(gAudio.next)) gAudio.next++;
    if (gAudio.inFlight != kInFlightMax) {
        gAudio.outputFault = true;
        stopOutput();
        return;
    }
    __atomic_or_fetch(&gAudio.ctl->state, ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + 1;
}

void stopOutput() {
    if (!gAudio.running) return;
    if (!gAudio.outputFault && (gAudio.dsp.lastOut[0] || gAudio.dsp.lastOut[1])) {
        xueying_audio::Period fade;
        xueying_audio::fillFadeOutPeriod(gAudio.dsp, fade);
        submitRawPeriod(fade);
        xueying_audio::Period zero = {};
        submitRawPeriod(zero);
        IOSleep(6);
    }
    gAudio.running = false;
    gAudio.hwMuted = false;
    ar_stream_retire(&gAudio.playback);
    gAudio.inFlight = 0;
    powerDownAmps();
    uint8_t b[GPR_MAX_PACKET];
    if (!command(xar_graph_cmd(b, sizeof b, kPort, nextToken(), AR_OP_GRAPH_STOP, 1), b, AR_OP_GRAPH_STOP)) {
        gAudio.playback.poisoned = 1;
        gAudio.outputBlocked = true;
    }
    gAudio.outputFault = false;
    gAudio.outputRetry = nowMs() + 1000u;
    __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
    if (gAudio.outputBlocked) __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioOutputReady, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 16);
}

void syncOutputMute() {
    const uint32_t muted = (gAudio.ctl && (__atomic_load_n(&gAudio.ctl->state, __ATOMIC_ACQUIRE) & kAudioOutputMuted)) ? 1u : 0u;
    __atomic_store_n(&sheng_audio_muted, muted, __ATOMIC_RELEASE);
    if (!gAudio.running || gAudio.tone) return;
    const bool wantMuted = (muted != 0u);
    if (wantMuted == gAudio.hwMuted) return;
    if (wantMuted) {
        powerDownAmps();
        gAudio.hwMuted = true;
    } else if (powerUpAmps()) {
        gAudio.hwMuted = false;
    }
}

void handle(const ArAnswer &a) {
    if (a.opcode == AR_OP_WRITE_DONE) {
        uint32_t slot = 0;
        const int result = ar_stream_complete(&gAudio.playback, &a, &slot);
        if (!result) return;
        gAudio.outputProgress = nowMs();
        if (result < 0) {
            native_audio_stats[1] = static_cast<int32_t>(a.status);
            gAudio.outputFault = true;
            return;
        }
        native_audio_stats[5] = native_audio_stats[5] + 1;
        gAudio.ctl->periods_done = gAudio.ctl->periods_done + 1;
        if (gAudio.inFlight) gAudio.inFlight--;
        gAudio.done++;
        gAudio.ctl->out_frames = (gAudio.done - gAudio.first) * kPeriodFrames;
        if (gAudio.running && !gAudio.outputFault) {
            if (!gAudio.tone) syncPlayback();
            while (gAudio.inFlight < kInFlightMax && submit(gAudio.next)) gAudio.next++;
        }
    } else if (a.opcode == AR_OP_READ_DONE) {
        uint32_t slot = 0;
        const int result = ar_stream_complete(&gAudio.capture, &a, &slot);
        if (!result) return;
        gAudio.inputProgress = nowMs();
        if (result < 0) {
            native_audio_stats[1] = static_cast<int32_t>(a.status);
            gAudio.inputFault = true;
            return;
        }
        captured(a, slot);
    } else if (a.opcode == GPR_OP_BASIC_RESULT && a.status) {
        if (ar_stream_error(&gAudio.playback, &a)) {
            native_audio_stats[1] = static_cast<int32_t>(a.status);
            gAudio.outputFault = true;
        } else if (ar_stream_error(&gAudio.capture, &a)) {
            native_audio_stats[1] = static_cast<int32_t>(a.status);
            gAudio.inputFault = true;
        }
    }
}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IONotifier *gAudioSleepNotifier;
IOReturn audioSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t);
#endif

void serve(uint32_t ms) {
    const uint64_t end = ms ? nowMs() + ms : 0;
    for (;;) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (!ms && !gAudioSleepNotifier && IOService::getPMRootDomain())
            gAudioSleepNotifier = registerSleepWakeInterest(audioSleepWake, nullptr, nullptr);
#endif
        if (gAudio.running && (gAudio.outputFault || nowMs() - gAudio.outputProgress > 2000u ||
            !__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE))) stopOutput();
        if (gAudio.capturing && (gAudio.inputFault || nowMs() - gAudio.inputProgress > 2000u ||
            !__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE))) stopInput();
        if (!ms) {
            if (__atomic_load_n(&gAudio.sleepRequested, __ATOMIC_ACQUIRE)) {
                gAudio.wasSleeping = true;
                gAudio.stopAsked = 0;
                if (gAudio.running) stopOutput();
                if (gAudio.capturing) stopInput();
                __atomic_store_n(&gAudio.sleepAcked, __atomic_load_n(&gAudio.sleepSeq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
            } else {
                if (gAudio.wasSleeping) { gAudio.wasSleeping = false; gAudio.outputRetry = 0; gAudio.inputRetry = 0; }
                const uint32_t want = __atomic_load_n(&gAudio.want, __ATOMIC_ACQUIRE);
                if (want & ShengAudioOutputRunning) {
                    gAudio.stopAsked = 0;
                    if (!gAudio.running) startOutput();
                } else if (gAudio.running && !gAudio.stopAsked) {
                    gAudio.stopAsked = nowMs();
                } else if (gAudio.running && nowMs() - gAudio.stopAsked >= kKeepMs) {
                    gAudio.stopAsked = 0;
                    stopOutput();
                }
                if ((want & ShengAudioInputRunning) && !gAudio.capturing) startInput();
                if (!(want & ShengAudioInputRunning) && gAudio.capturing) stopInput();
                syncOutputMute();
            }
        }
        ArAnswer a;
        const uint32_t waitMs = (gAudio.running || gAudio.capturing) ? 50u : 1000u;
        if (ms ? nextAnswer(a, waitMs) : nextServeAnswer(a, waitMs)) handle(a);
        if (end && nowMs() >= end) return;
    }
}

void playTone() {
    const unsigned shift = (gAudio.atten / 6u > 15u) ? 15u : (gAudio.atten / 6u);
    for (uint32_t i = 0; i < kRingFrames; ++i)
        gAudio.out[2u * i] = gAudio.out[2u * i + 1u] = static_cast<int16_t>(kSine[i % 64u] >> shift);
    gAudio.tone = true;
    startOutput();
    serve(gAudio.toneMs);
    memset(gAudio.out, 0, kRingFrames * kChannels * 2u);
    serve(80u);
    stopOutput();
    gAudio.tone = false;
    memset(gAudio.out, 0, kRingFrames * kChannels * 2u);
}

bool publishService() {
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    native_audio_service_static_init();
    if (OSMetaClass::postModLoad(handle)) return false;
    sheng_audio_service_start();
    return true;
}

void audioThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "xueying-audio");
    const uint64_t start = nowMs();
    stage(10);
    if (!setupBuffer() || !setupShared()) { fail(10); return; }
    if (!setupSmmu()) { fail(11); return; }
    stage(20);
    if (!setupPins()) { fail(20); return; }
    stage(30);
    if (!setupClocks()) { fail(30); return; }
    if (!setupSe6()) { fail(31); return; }
    stage(40);
    if (!setupAmps()) { fail(40); return; }
    stage(50);
    static const ShengAdspClient client = {dspState, dspReceive};
    gAudio.channel = sheng_adsp_channel("adsp_apps", kIntentSize, kIntentCount, 0, &client, nullptr);
    if (!gAudio.channel) { fail(50); return; }
    if (!waitUp(60000u)) { fail(51); return; }
    stage(51);
    if (!dspReady()) { fail(51); return; }
    stage(52);
    if (!openGraphs()) return;
    stage(56);
    if (gAudio.toneMs && !gAudio.outputBlocked) playTone();
    unsigned micEnabled = 1u;
    PE_parse_boot_argn("audio-mic", &micEnabled, sizeof micEnabled);
    if (micEnabled) micBringUp();
    stage(58);
    if (!publishService()) { fail(58); return; }
    const uint32_t ready = (gAudio.outputBlocked ? 0u : ShengAudioOutputReady) |
                           (gAudio.micReady ? ShengAudioInputReady : 0u);
    __atomic_or_fetch(&gAudio.ctl->state, ready, __ATOMIC_RELEASE);
    __atomic_store_n(&gAudio.serving, 1u, __ATOMIC_RELEASE);
    native_audio_stats[15] = static_cast<int32_t>(nowMs() - start);
    stage(60);
    serve(0u);
}

#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IOReturn audioSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    switch (message) {
    case kIOMessageSystemWillSleep:
        sheng_audio_sleep_quiesce();
        break;
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemHasPoweredOn:
        if (gAudioStorage) {
            __atomic_store_n(&gAudio.sleepRequested, 0u, __ATOMIC_RELEASE);
            wakeAudioLoop();
        }
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}
#endif
} // namespace

extern "C" void sheng_audio_sleep_quiesce(void) {
    if (!gAudioStorage || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return;
    const uint32_t already = __atomic_exchange_n(&gAudio.sleepRequested, 1u, __ATOMIC_ACQ_REL);
    const uint32_t seq = already ? __atomic_load_n(&gAudio.sleepSeq, __ATOMIC_ACQUIRE)
                                 : __atomic_add_fetch(&gAudio.sleepSeq, 1u, __ATOMIC_ACQ_REL);
    wakeAudioLoop();
    for (unsigned i = 0; i < 100u; ++i) {
        if (static_cast<int32_t>(__atomic_load_n(&gAudio.sleepAcked, __ATOMIC_ACQUIRE) - seq) >= 0) break;
        IOSleep(5);
    }
}

extern "C" const ShengAudioDiag *sheng_audio_diag(void) {
    return (gAudioStorage && gAudio.ctl)
        ? reinterpret_cast<const ShengAudioDiag *>(reinterpret_cast<const uint8_t *>(gAudio.ctl) + SHENG_AUDIO_DIAG_OFFSET)
        : nullptr;
}

extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type) {
    if (!gAudioStorage || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return nullptr;
    IOBufferMemoryDescriptor *m = (type == ShengAudioMemoryControl) ? gAudio.control.get() :
                                  (type == ShengAudioMemoryOutput) ? gAudio.outRing.get() :
                                  (type == ShengAudioMemoryInput) ? gAudio.inRing.get() : nullptr;
    if (m) m->retain();
    return m;
}

extern "C" int sheng_audio_request(uint32_t selector) {
    if (!gAudioStorage || !__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) return -1;
    const uint64_t slot = __atomic_fetch_add(&native_audio_requests[16], 1u, __ATOMIC_RELAXED) % 16u;
    native_audio_requests[slot] = (nowMs() << 4) | (selector & 15u);
    switch (selector) {
    case ShengAudioStartOutput: __atomic_or_fetch(&gAudio.want, ShengAudioOutputRunning, __ATOMIC_ACQ_REL); break;
    case ShengAudioStopOutput: __atomic_and_fetch(&gAudio.want, ~ShengAudioOutputRunning, __ATOMIC_ACQ_REL); break;
    case ShengAudioStartInput: __atomic_or_fetch(&gAudio.want, ShengAudioInputRunning, __ATOMIC_ACQ_REL); break;
    case ShengAudioStopInput: __atomic_and_fetch(&gAudio.want, ~ShengAudioInputRunning, __ATOMIC_ACQ_REL); break;
    default:
        return -1;
    }
    wakeAudioLoop();
    return 0;
}

extern "C" void sheng_audio_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("audio", &mode, sizeof mode) || !mode || mode > 15u || native_audio_stats[0]) return;
    if (!gAudioStorage) gAudioStorage = static_cast<Audio *>(IOMallocType(Audio));
    if (!gAudioStorage) { fail(2); return; }
    gAudio.mode = mode;
    gAudio.toneMs = (mode & 2u) ? 1000u : 0u;
    gAudio.atten = 24u;
    PE_parse_boot_argn("audio-tone-ms", &gAudio.toneMs, sizeof gAudio.toneMs);
    PE_parse_boot_argn("audio-atten", &gAudio.atten, sizeof gAudio.atten);
    native_audio_stats[0] = 1;
    if (!sheng_adsp_channel || !sheng_adsp_send) { fail(1); return; }
    gAudio.lock = IOLockAlloc();
    gAudio.ringLock = IOSimpleLockAlloc();
    gAudio.ring = static_cast<Audio::RingSlot *>(IOMallocZeroData(sizeof(Audio::RingSlot) * kRing));
    if (!gAudio.lock || !gAudio.ringLock || !gAudio.ring) { fail(2); return; }
    thread_t thread = nullptr;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    if (kernel_thread_start_priority(audioThread, nullptr, BASEPRI_PREEMPT_HIGH, &thread) != KERN_SUCCESS) { fail(3); return; }
#else
    if (kernel_thread_start(audioThread, nullptr, &thread) != KERN_SUCCESS) { fail(3); return; }
#endif
    thread_deallocate(thread);
}
