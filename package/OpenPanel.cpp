// SPDX-License-Identifier: BSD-2-Clause-Patent
// OnePlus Open (CPH2551 / xueying) inner OLED panel (AC052 P 3 A0003) brightness over DSI0 TPG command FIFO,
// plus outer cover OLED panel (AC052 S 3 A0001) turn-off over cover splash framebuffer clear + DSI1 DCS off.
// Verified in xueying_live.dtb:
//   /soc/qcom,mdss_dsi_ctrl0@ae94000 (qcom,dsi-ctrl-hw-v2.7, qcom,dsi-ctrl-num = <0>)
//   /soc/qcom,mdss_dsi_ctrl1@ae96000 (qcom,dsi-ctrl-hw-v2.7, cover panel AC052 S 3 A0001)
//   /soc/qcom,mdss_mdp@ae00000/qcom,mdss_dsi_panel_AC052_P_3_A0003_dsc_cmd_pvt:
//     qcom,mdss-dsi-panel-type = "dsi_cmd_mode"
//     qcom,mdss-dsi-bl-pmic-control-type = "bl_ctrl_dcs"
//     qcom,mdss-dsi-bl-inverted-dbv = <true> (DCS 0x51, big-endian hi lo)
//     qcom,mdss-dsi-dma-trigger = "trigger_sw"
//     qcom,mdss-dsi-hbm-off-command = 39 00 00 00 00 00 03 51 0d bb
//     oplus,dsi-bl-normal-max-level = 0xbf3 (3059), qcom,mdss-dsi-bl-max-level = 0xffe (4094), default = 0x666 (1638)
//   /soc/qcom,mdss_mdp@ae00000/qcom,mdss_dsi_panel_AC052_S_3_A0001_dsc_cmd:
//     1116x2484, qcom,mdss-dsi-off-command = 05 00 00 00 14 00 01 28 05 00 00 00 78 00 01 10
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>

// [0] stage (1 mapped, negative step failed), [1] HW_VERSION, [2] DSI_CTRL, [3] COMMAND_MODE_DMA_CTRL,
// [4] TRIG_CTRL, [5] INT_CTRL, [6] commands sent, [7] commands timed out, [8] last command us,
// [9] last level written, [10] longest command us, [11] dark flag (1 when level == 0)
//
// open_cover_stats:
// [0] overall status (1 ok, 0 disabled via cover-off=0, negative skipped/error)
// [1] cover FB clear result (1 cleared, 0 skipped/geometry mismatch, -1 MDSS gate off, -2 map/console error)
// [2] DSI1 HW_VERSION (0x000), [3] DSI1 DSI_CTRL (0x004)
// [4] DSI1 DCS 0x51 0x00 0x00 rc, [5] DSI1 DCS 0x28 rc, [6] DSI1 DCS 0x10 rc
// [7] cover FB physical address observed from VIG2/VIG3
extern "C" {
volatile int32_t open_panel_stats[12];
volatile int32_t open_cover_stats[8];
}

namespace {
constexpr uint64_t kDsi0 = 0x0ae94000ULL, kDsi1 = 0x0ae96000ULL, kDsiBytes = 0x1000ULL;
constexpr uint64_t kDispCcA = 0x0af08000ULL, kDispCcB = 0x0af09000ULL, kGateBytes = 0x1000ULL;
constexpr uint64_t kVig2 = 0x0ae09000ULL, kVig3 = 0x0ae0b000ULL, kPipeBytes = 0x1000ULL;
constexpr uint64_t kSplashBase = 0xb8000000ULL, kSplashEnd = 0xbab00000ULL;
constexpr uint32_t kCoverWidth = 1116u, kCoverHeight = 2484u, kCoverStride = kCoverWidth * 4u;
constexpr uint64_t kCoverFbBytes = static_cast<uint64_t>(kCoverStride) * kCoverHeight;
constexpr uint32_t kDsiV27Mask = 0xffff0000u, kDsiV27 = 0x20070000u;

constexpr uint32_t kHwVersion = 0x000, kCtrl = 0x004, kActiveV = 0x028, kDmaCtrl = 0x03c, kDmaLength = 0x04c,
                   kTrigCtrl = 0x084, kSwTrigger = 0x090, kScheduleCtrl = 0x100, kScheduleCtrl2 = 0x104,
                   kIntCtrl = 0x110, kTpgCtrl = 0x15c, kTpgInit = 0x17c, kTpgFifoReset = 0x1ec;
constexpr uint32_t kCtrlVideo = 1u << 1, kCtrlCommand = 1u << 2;
constexpr uint32_t kMaxLevel = 4094, kTimeoutUs = 50000;

IOMemoryMap *gMap;
volatile uint32_t *gDsi;
IOLock *gLock;
volatile uint32_t gDark;

uint32_t rdReg(volatile uint32_t *base, uint32_t reg) { return base[reg / 4]; }
void wrReg(volatile uint32_t *base, uint32_t reg, uint32_t value) {
    base[reg / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t rd(uint32_t reg) { return rdReg(gDsi, reg); }
void wr(uint32_t reg, uint32_t value) { wrReg(gDsi, reg, value); }

volatile uint32_t *mapRange(uint64_t base, uint64_t size, IOOptionBits cacheMode, IOMemoryMap *&mapOut) {
    mapOut = nullptr;
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    if (!memory) return nullptr;
    IOMemoryMap *map = memory->map(kIOMapAnywhere | cacheMode);
    memory->release();
    if (!map) return nullptr;
    volatile uint32_t *va = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    if (!va) {
        map->release();
        return nullptr;
    }
    mapOut = map;
    return va;
}

bool mdssGatesActive() {
    IOMemoryMap *mapA = nullptr;
    IOMemoryMap *mapB = nullptr;
    volatile uint32_t *a = mapRange(kDispCcA, kGateBytes, kIOMapInhibitCache, mapA);
    volatile uint32_t *b = mapRange(kDispCcB, kGateBytes, kIOMapInhibitCache, mapB);
    bool active = false;
    if (a && b) {
        const uint32_t a0 = rdReg(a, 0x000);
        const uint32_t a1 = rdReg(a, 0x00c);
        const uint32_t a2 = rdReg(a, 0x0a4);
        const uint32_t b0 = rdReg(b, 0x000);
        const uint32_t b1 = rdReg(b, 0x004);
        active = !(a0 & 1u) && (a1 & 0x80000001u) == 1u && (a2 & 0x80000001u) == 1u &&
                 (b0 & 0x80000007u) == 0x80000000u && (b1 & 0x18000u) == 0x10000u;
    }
    if (mapB) mapB->release();
    if (mapA) mapA->release();
    return active;
}

int clearCoverFramebuffer() {
    PE_Video video = {};
    if (PE_current_console(&video) || !video.v_baseAddr || !video.v_height || !video.v_rowBytes ||
        video.v_rowBytes > UINT64_MAX / video.v_height) {
        return -2;
    }
    const uint64_t innerStart = video.v_baseAddr;
    const uint64_t innerBytes = static_cast<uint64_t>(video.v_rowBytes) * video.v_height;
    if (innerBytes > UINT64_MAX - innerStart) return -2;

    IOMemoryMap *map2 = nullptr;
    IOMemoryMap *map3 = nullptr;
    volatile uint32_t *vig2 = mapRange(kVig2, kPipeBytes, kIOMapInhibitCache, map2);
    volatile uint32_t *vig3 = mapRange(kVig3, kPipeBytes, kIOMapInhibitCache, map3);
    if (!vig2 || !vig3) {
        if (map3) map3->release();
        if (map2) map2->release();
        return -2;
    }
    const uint32_t size2 = rdReg(vig2, 0x00), src2 = rdReg(vig2, 0x14), stride2 = rdReg(vig2, 0x24);
    const uint32_t size3 = rdReg(vig3, 0x00), src3 = rdReg(vig3, 0x14), stride3 = rdReg(vig3, 0x24);
    map3->release();
    map2->release();

    open_cover_stats[7] = static_cast<int32_t>(src2);
    const uint64_t coverStart = static_cast<uint64_t>(src2);
    const uint64_t coverEnd = coverStart + kCoverFbBytes;
    const bool geometryOk = (src2 == src3) && (stride2 == stride3) && (size2 == size3) &&
                            (stride2 == kCoverStride) && ((size2 >> 16) == kCoverHeight) &&
                            ((size2 & 0xffffu) == (kCoverWidth / 2u)) && ((src2 & 3u) == 0u) &&
                            (coverStart >= kSplashBase) && (coverEnd <= kSplashEnd) &&
                            (coverEnd <= innerStart || innerStart + innerBytes <= coverStart);
    if (!geometryOk) return 0;

    const uint64_t mapStart = coverStart & ~0xfffULL;
    const uint64_t mapEnd = (coverEnd + 0xfffULL) & ~0xfffULL;
    IOMemoryMap *fbMap = nullptr;
    volatile uint32_t *fbVa = mapRange(mapStart, mapEnd - mapStart, kIOMapWriteCombineCache, fbMap);
    if (!fbVa || !fbMap) return -2;

    const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(fbVa) + static_cast<size_t>(coverStart - mapStart);
    if ((src2 & 7u) == 0u) {
        volatile uint64_t *p = reinterpret_cast<volatile uint64_t *>(baseAddr);
        const size_t words = static_cast<size_t>(kCoverFbBytes / 8u);
        for (size_t i = 0; i < words; ++i) p[i] = 0ull;
    } else {
        volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(baseAddr);
        const size_t words = static_cast<size_t>(kCoverFbBytes / 4u);
        for (size_t i = 0; i < words; ++i) p[i] = 0u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    fbMap->release();
    return 1;
}

int sendPacketOn(volatile uint32_t *dsi, const uint32_t *words, unsigned count, bool recordPrimaryStats) {
    const uint64_t began = mach_absolute_time();
    wrReg(dsi, kTrigCtrl, (rdReg(dsi, kTrigCtrl) & ~((1u << 16) | 0xfu)) | 0x4u);
    const bool video = (rdReg(dsi, kCtrl) & kCtrlVideo) != 0u;
    if (video) wrReg(dsi, kScheduleCtrl, (1u << 28) | (((rdReg(dsi, kActiveV) >> 16) & 0xffffu) + 1u));
    wrReg(dsi, kCtrl, rdReg(dsi, kCtrl) | kCtrlCommand);
    wrReg(dsi, kIntCtrl, (rdReg(dsi, kIntCtrl) & ~((1u << 24) | (1u << 28))) | 1u);
    wrReg(dsi, kTpgCtrl, (1u << 1) | (1u << 2) | (3u << 16));
    for (unsigned i = 0; i < count; ++i) wrReg(dsi, kTpgInit, words[i]);
    if (count & 1u) wrReg(dsi, kTpgInit, 0);
    const uint32_t dma = rdReg(dsi, kDmaCtrl) & ~((1u << 31) | (1u << 30) | (1u << 26));
    wrReg(dsi, kDmaCtrl, dma | (1u << 28));
    wrReg(dsi, kDmaLength, count * 4u);
    wrReg(dsi, kSwTrigger, 1);
    int rc = -1;
    for (uint32_t waited = 0; waited < kTimeoutUs; waited += 20u) {
        if (rdReg(dsi, kIntCtrl) & 1u) {
            rc = 0;
            break;
        }
        IODelay(20);
    }
    wrReg(dsi, kIntCtrl, (rdReg(dsi, kIntCtrl) & ~((1u << 24) | (1u << 28))) | 1u);
    wrReg(dsi, kTpgCtrl, 0);
    wrReg(dsi, kTpgFifoReset, 1);
    IODelay(1);
    wrReg(dsi, kTpgFifoReset, 0);
    wrReg(dsi, kTrigCtrl, (rdReg(dsi, kTrigCtrl) & ~((1u << 16) | 0xfu)) | 0x4u);
    if (video) {
        wrReg(dsi, kScheduleCtrl2, 0);
        wrReg(dsi, kScheduleCtrl, 0);
    }
    if (recordPrimaryStats) {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        const int32_t us = static_cast<int32_t>(ns / 1000u);
        open_panel_stats[8] = us;
        if (us > open_panel_stats[10]) open_panel_stats[10] = us;
        open_panel_stats[6] = open_panel_stats[6] + 1;
        if (rc) open_panel_stats[7] = open_panel_stats[7] + 1;
    }
    return rc;
}

int sendPacket(const uint32_t *words, unsigned count) {
    return sendPacketOn(gDsi, words, count, true);
}

uint32_t longHeader(unsigned bytes) { return 0xc0000000u | (0x39u << 16) | bytes; }
uint32_t shortHeader(uint8_t cmd) { return 0x80000000u | (0x05u << 16) | cmd; }
}  // namespace

extern "C" int open_panel_open(void) {
    if (gDsi) return 0;
    if (open_panel_stats[0] < 0) return -1;
    gLock = IOLockAlloc();
    IODeviceMemory *memory = IODeviceMemory::withRange(kDsi0, kDsiBytes);
    gMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    volatile uint32_t *dsi = gMap ? reinterpret_cast<volatile uint32_t *>(gMap->getVirtualAddress()) : nullptr;
    if (!gLock || !dsi) {
        open_panel_stats[0] = -1;
        return -1;
    }
    gDsi = dsi;
    open_panel_stats[1] = static_cast<int32_t>(rd(kHwVersion));
    open_panel_stats[2] = static_cast<int32_t>(rd(kCtrl));
    open_panel_stats[3] = static_cast<int32_t>(rd(kDmaCtrl));
    open_panel_stats[4] = static_cast<int32_t>(rd(kTrigCtrl));
    open_panel_stats[5] = static_cast<int32_t>(rd(kIntCtrl));
    if (!(rd(kCtrl) & 1u)) {
        gDsi = nullptr;
        open_panel_stats[0] = -2;
        return -1;
    }
    open_panel_stats[0] = 1;
    return 0;
}

extern "C" void open_cover_panel_off(void) {
    unsigned enabled = 1u;
    PE_parse_boot_argn("cover-off", &enabled, sizeof enabled);
    if (!enabled) {
        open_cover_stats[0] = 0;
        return;
    }
    open_cover_stats[4] = -2;
    open_cover_stats[5] = -2;
    open_cover_stats[6] = -2;
    if (!mdssGatesActive()) {
        open_cover_stats[1] = -1;
        open_cover_stats[0] = -1;
        IOLog("open cover: MDSS gates inactive, skipped\n");
        return;
    }
    const int fbRc = clearCoverFramebuffer();
    open_cover_stats[1] = fbRc;

    IOMemoryMap *dsi1Map = nullptr;
    volatile uint32_t *dsi1 = mapRange(kDsi1, kDsiBytes, kIOMapInhibitCache, dsi1Map);
    if (dsi1) {
        const uint32_t hw = rdReg(dsi1, kHwVersion);
        const uint32_t ctrl = rdReg(dsi1, kCtrl);
        open_cover_stats[2] = static_cast<int32_t>(hw);
        open_cover_stats[3] = static_cast<int32_t>(ctrl);
        if ((hw & kDsiV27Mask) == kDsiV27 && (ctrl & 1u) != 0u) {
            const uint32_t zeroBl[2] = {longHeader(3u), 0x00000051u};
            const int rcBl = sendPacketOn(dsi1, zeroBl, 2u, false);
            open_cover_stats[4] = rcBl;
            if (rcBl == 0) {
                const uint32_t dispOff[1] = {shortHeader(0x28u)};
                const int rcOff = sendPacketOn(dsi1, dispOff, 1u, false);
                open_cover_stats[5] = rcOff;
                IOSleep(20);
                const uint32_t sleepIn[1] = {shortHeader(0x10u)};
                const int rcSlp = sendPacketOn(dsi1, sleepIn, 1u, false);
                open_cover_stats[6] = rcSlp;
            }
        }
    }
    if (dsi1Map) dsi1Map->release();
    open_cover_stats[0] = (fbRc > 0 || open_cover_stats[4] == 0) ? 1 : -1;
    IOLog("open cover: fb=%d dsi1 hw=%08x ctrl=%08x bl=%d off=%d slp=%d src=%08x\n",
          open_cover_stats[1], static_cast<uint32_t>(open_cover_stats[2]),
          static_cast<uint32_t>(open_cover_stats[3]), open_cover_stats[4],
          open_cover_stats[5], open_cover_stats[6], static_cast<uint32_t>(open_cover_stats[7]));
}

// AC052 P 3 A0003 direct 3-byte MIPI DCS 0x51 long write (big-endian DBV hi, lo). Level 0 turns OLED pixels completely off.
extern "C" int open_panel_level(uint32_t level) {
    if (!gDsi) return -1;
    if (level > kMaxLevel) level = kMaxLevel;
    const uint32_t brightness[2] = {
        longHeader(3u),
        0x51u | (((level >> 8) & 0xffu) << 8) | ((level & 0xffu) << 16),
    };
    IOLockLock(gLock);
    const int rc = sendPacket(brightness, 2u);
    IOLockUnlock(gLock);
    if (!rc) {
        const uint32_t dark = (level == 0u) ? 1u : 0u;
        __atomic_store_n(&gDark, dark, __ATOMIC_RELEASE);
        open_panel_stats[9] = static_cast<int32_t>(level);
        open_panel_stats[11] = static_cast<int32_t>(dark);
    }
    return rc;
}

extern "C" uint32_t open_panel_is_dark(void) {
    return __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
}
