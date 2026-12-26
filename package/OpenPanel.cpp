// SPDX-License-Identifier: BSD-2-Clause-Patent
// OnePlus Open (CPH2551 / xueying) inner OLED panel (AC052 P 3 A0003) brightness over DSI0 TPG command FIFO.
// Verified in xueying_live.dtb:
//   /soc/qcom,mdss_dsi_ctrl0@ae94000 (qcom,dsi-ctrl-hw-v2.7, qcom,dsi-ctrl-num = <0>)
//   /soc/qcom,mdss_mdp@ae00000/qcom,mdss_dsi_panel_AC052_P_3_A0003_dsc_cmd_pvt:
//     qcom,mdss-dsi-panel-type = "dsi_cmd_mode"
//     qcom,mdss-dsi-bl-pmic-control-type = "bl_ctrl_dcs"
//     qcom,mdss-dsi-bl-inverted-dbv = <true> (DCS 0x51, big-endian hi lo)
//     qcom,mdss-dsi-dma-trigger = "trigger_sw"
//     qcom,mdss-dsi-hbm-off-command = 39 00 00 00 00 00 03 51 0d bb
//     oplus,dsi-bl-normal-max-level = 0xbf3 (3059), qcom,mdss-dsi-bl-max-level = 0xffe (4094), default = 0x666 (1638)
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <mach/mach_time.h>

// [0] stage (1 mapped, negative step failed), [1] HW_VERSION, [2] DSI_CTRL, [3] COMMAND_MODE_DMA_CTRL,
// [4] TRIG_CTRL, [5] INT_CTRL, [6] commands sent, [7] commands timed out, [8] last command us,
// [9] last level written, [10] longest command us, [11] dark flag (1 when level == 0)
extern "C" {
volatile int32_t open_panel_stats[12];
}

namespace {
constexpr uint64_t kDsi0 = 0x0ae94000, kDsiBytes = 0x1000;
constexpr uint32_t kHwVersion = 0x000, kCtrl = 0x004, kActiveV = 0x028, kDmaCtrl = 0x03c, kDmaLength = 0x04c,
                   kTrigCtrl = 0x084, kSwTrigger = 0x090, kScheduleCtrl = 0x100, kScheduleCtrl2 = 0x104,
                   kIntCtrl = 0x110, kTpgCtrl = 0x15c, kTpgInit = 0x17c, kTpgFifoReset = 0x1ec;
constexpr uint32_t kCtrlVideo = 1u << 1, kCtrlCommand = 1u << 2;
constexpr uint32_t kMaxLevel = 4094, kTimeoutUs = 50000;

IOMemoryMap *gMap;
volatile uint32_t *gDsi;
IOLock *gLock;
volatile uint32_t gDark;

uint32_t rd(uint32_t reg) { return gDsi[reg / 4]; }
void wr(uint32_t reg, uint32_t value) {
    gDsi[reg / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

int sendPacket(const uint32_t *words, unsigned count) {
    const uint64_t began = mach_absolute_time();
    wr(kTrigCtrl, (rd(kTrigCtrl) & ~((1u << 16) | 0xfu)) | 0x4u);
    const bool video = (rd(kCtrl) & kCtrlVideo) != 0u;
    if (video) wr(kScheduleCtrl, (1u << 28) | (((rd(kActiveV) >> 16) & 0xffffu) + 1u));
    wr(kCtrl, rd(kCtrl) | kCtrlCommand);
    wr(kIntCtrl, (rd(kIntCtrl) & ~((1u << 24) | (1u << 28))) | 1u);
    wr(kTpgCtrl, (1u << 1) | (1u << 2) | (3u << 16));
    for (unsigned i = 0; i < count; ++i) wr(kTpgInit, words[i]);
    if (count & 1u) wr(kTpgInit, 0);
    const uint32_t dma = rd(kDmaCtrl) & ~((1u << 31) | (1u << 30) | (1u << 26));
    wr(kDmaCtrl, dma | (1u << 28));
    wr(kDmaLength, count * 4u);
    wr(kSwTrigger, 1);
    int rc = -1;
    for (uint32_t waited = 0; waited < kTimeoutUs; waited += 20u) {
        if (rd(kIntCtrl) & 1u) {
            rc = 0;
            break;
        }
        IODelay(20);
    }
    wr(kIntCtrl, (rd(kIntCtrl) & ~((1u << 24) | (1u << 28))) | 1u);
    wr(kTpgCtrl, 0);
    wr(kTpgFifoReset, 1);
    IODelay(1);
    wr(kTpgFifoReset, 0);
    wr(kTrigCtrl, (rd(kTrigCtrl) & ~((1u << 16) | 0xfu)) | 0x4u);
    if (video) {
        wr(kScheduleCtrl2, 0);
        wr(kScheduleCtrl, 0);
    }
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    const int32_t us = static_cast<int32_t>(ns / 1000u);
    open_panel_stats[8] = us;
    if (us > open_panel_stats[10]) open_panel_stats[10] = us;
    open_panel_stats[6] = open_panel_stats[6] + 1;
    if (rc) open_panel_stats[7] = open_panel_stats[7] + 1;
    return rc;
}

uint32_t longHeader(unsigned bytes) { return 0xc0000000u | (0x39u << 16) | bytes; }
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
