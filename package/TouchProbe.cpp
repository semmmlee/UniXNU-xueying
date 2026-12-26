// SPDX-License-Identifier: BSD-2-Clause-Patent
// OnePlus Open (CPH2551 / xueying): staged bring-up of the inner Goodix GT9966 touch controller on QUP1 SE4.
// Boot arguments accept both canonical (touch=4, touch-hz, touch-flip, touch-poll, touch-rail, touch-delay)
// and sheng-prefixed (sheng-touch=4, ...) forms.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <string.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <IOKit/IOLocks.h>
#include <pexpert/pexpert.h>
#include "AppsSmmuLock.h"
extern "C" {
#include "GeniSpi.h"
#include "GoodixGt9966.h"
#include "QcomRpmh.h"
#include "TouchBoard.h"
#include "TouchTrace.h"
#include "SmmuBypass.h"
}

#define TOUCH_SLOTS 12

extern "C" {
char native_touch_rows[4][120];
char native_touch_trace[8][120];
volatile uint32_t native_touch_loop_step;
volatile uint32_t native_touch_stage_req, native_touch_stage_done, native_touch_step, native_touch_frames,
    native_touch_valid, native_touch_contacts, native_touch_hid_reports;
volatile int native_touch_error;
volatile int native_touch_last_x = -1, native_touch_last_y = -1;
volatile uint32_t native_touch_seq;
volatile uint32_t native_touch_count;
volatile int native_touch_xs[TOUCH_SLOTS], native_touch_ys[TOUCH_SLOTS], native_touch_ids[TOUCH_SLOTS];
volatile int32_t native_touch_strokes[16][7];
volatile uint32_t native_touch_stroke_count;
volatile int32_t native_touch_extent[4] = {0x7fffffff, -1, 0x7fffffff, -1};
volatile uint32_t native_touch_jitter[3];
volatile uint32_t native_touch_hold[14];
volatile uint32_t native_swipe_stats[16];
volatile uint32_t native_touch_irq_stats[4];
volatile uint32_t native_touch_cost[9];
volatile uint32_t native_touch_gt9966[8];
}

namespace {
struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};

bool parseArgPair(const char *primary, const char *fallback, void *out, unsigned size) {
    return PE_parse_boot_argn(primary, out, (int)size) || PE_parse_boot_argn(fallback, out, (int)size);
}

bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

// Two 4 KiB DMA buffers mapped through the apps_smmu bypass bank; handles up to 1024B ic_info + prefix cleanly.
constexpr size_t kDmaBytes = 4096;
constexpr size_t kBufBytes = 1088;

void cacheRange(void *p, size_t len, int op) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4u << ((ctr >> 16) & 15);
    uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len;
    for (; a < end; a += line) {
        if (op == 0) __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
        else if (op == 1) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
void dmaClean(void *, void *p, size_t len) {cacheRange(p, len, 0);}
void dmaCleanInval(void *, void *p, size_t len) {cacheRange(p, len, 1);}
void dmaInval(void *, void *p, size_t len) {cacheRange(p, len, 2);}
uint32_t smmuRd(void *ctx, unsigned o) {return rd32(reinterpret_cast<uintptr_t>(ctx), o);}
void smmuWr(void *ctx, unsigned o, uint32_t v) {wr32(reinterpret_cast<uintptr_t>(ctx), o, v);}
int smmuErrorCode(const char *e) {
    static const char *const names[] = {"SMMU AArch64 stage 1 unsupported", "DMA exceeds SMMU address width", "unsupported SMMU geometry",
        "conflicting stream mapping", "reserved context bank is not a bypass bank", "no free stream-match group",
        "SMMU bypass bank readback", "SMMU stream context readback", "SMMU stream mapping readback"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) if (strcmp(e, names[i]) == 0) return static_cast<int>(i) + 1;
    return 99;
}

uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
void ioDelayUs(void *, unsigned us) {
    if (us > 50) {IODelay(us); return;}
    uint64_t frequency = 0, start = 0, now = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(start));
    const uint64_t ticks = (frequency ? frequency : 19200000) * us / 1000000 + 1;
    do {__asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));} while (now - start < ticks);
}

struct Session {
    Region gccLow, gccS4, gccHalt, gccVote, tlmmIrq, tlmmSpi, tlmmReset, tlmmAvdd, wrapper, se, smmu, rsc;
    IOBufferMemoryDescriptor *dmaMem;
    uint64_t dmaPhys;
    int smmuSlot, smmuBank, smmuErr;
    unsigned ringN;
    uint32_t ringLen[6];
    uint8_t ringTx[6][8], ringRx[6][8];
    int loopRc = 99;
    uint8_t loopRx[8];
    struct geni_spi spi;
    struct gt9966 tc;
    uint32_t vals[40];
    int lastRc = 0;
    uint32_t lastLen = 0, xIrq = 0, xGeni = 0, xTx = 0, xRx = 0;
    uint64_t levelHz[TB_DFS_LEVELS];
    unsigned level = 0, div = 0;
    uint64_t actualHz = 0;
    uint32_t vddAddr = 0, rscId = 0, railPolls = 0;
    int railRc = 99;
    uint32_t delayCounters = 0;
};

int gtBusXfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    Session *s = static_cast<Session *>(ctx);
    if (!len || len > kBufBytes) return -90;
    int rc = geni_spi_transfer(&s->spi, tx, rx, len, 0);
    unsigned i = s->ringN++ % 6;
    s->ringLen[i] = static_cast<uint32_t>(len);
    for (unsigned k = 0; k < 8; ++k) {
        s->ringTx[i][k] = (tx && k < len) ? tx[k] : 0;
        s->ringRx[i][k] = (rx && k < len && !rc) ? rx[k] : 0;
    }
    if (rc && !s->lastRc) {
        s->lastRc = rc;
        s->lastLen = static_cast<uint32_t>(len);
        s->xIrq = s->spi.snap_irq;
        s->xGeni = s->spi.snap_status;
        s->xTx = s->spi.snap_txfs;
        s->xRx = s->spi.snap_rxfs;
    }
    return rc;
}
void gtSleep(void *, unsigned ms) {IOSleep(ms);}

void fail(unsigned step, int code) {
    if (!native_touch_error) {
        native_touch_step = step;
        native_touch_error = code ? code : -1;
        IOLog("[gt9966] fail step=%u err=%d\n", step, native_touch_error);
    }
}

void rows(const Session &s);
void mark(const Session &s, unsigned step) {native_touch_step = step; rows(s);}

struct Out {
    char *p; size_t cap, n;
    void add(const char *fmt, unsigned a = 0, unsigned b = 0) {
        if (n + 1 >= cap) return;
        int w = snprintf(p + n, cap - n, fmt, a, b);
        if (w < 0) return;
        n = (n + static_cast<size_t>(w) >= cap) ? cap - 1 : n + static_cast<size_t>(w);
    }
    void hex(uint8_t v) {add("%02x", v);}
};

void traceRows(const Session &s) {
    Out l = {native_touch_trace[0], sizeof native_touch_trace[0], 0};
    l.p[0] = 0;
    l.add("TCH loop rc%d rx", static_cast<unsigned>(s.loopRc));
    for (unsigned k = 0; k < 8; ++k) l.hex(s.loopRx[k]);
    l.add(" reads%u reports%u", native_touch_gt9966[0], native_touch_gt9966[1]);
    l.add(" other%u restart%u", native_touch_gt9966[2], native_touch_gt9966[3]);
    l.add(" fail%u last%d", native_touch_gt9966[4], native_touch_gt9966[5]);
    for (unsigned r = 0; r < 2; ++r) {
        Out o = {native_touch_trace[1 + r], sizeof native_touch_trace[1 + r], 0};
        o.p[0] = 0;
        o.add("TCH last");
        for (unsigned j = 0; j < 2; ++j) {
            unsigned k = r * 2 + j;
            if (s.ringN < 4 && k >= s.ringN) break;
            unsigned seq = s.ringN >= 4 ? s.ringN - 4 + k : k;
            unsigned i = seq % 6;
            o.add(" #%u len%u tx", seq, s.ringLen[i]);
            for (unsigned q = 0; q < 8 && q < s.ringLen[i]; ++q) o.hex(s.ringTx[i][q]);
            o.add(" rx");
            for (unsigned q = 0; q < 8 && q < s.ringLen[i]; ++q) o.hex(s.ringRx[i][q]);
            o.add(" |");
        }
    }
    for (unsigned r = 3; r < 8; ++r) native_touch_trace[r][0] = 0;
}

void rows(const Session &s) {
    traceRows(s);
    const uint32_t *v = s.vals;
    snprintf(native_touch_rows[0], sizeof native_touch_rows[0],
        "TCH s%u/%u st%u e%d vote%08x h%08x %08x %08x %08x %08x gp%08x dfs%08x",
        native_touch_stage_done, native_touch_stage_req, native_touch_step, native_touch_error,
        v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    snprintf(native_touch_rows[1], sizeof native_touch_rows[1],
        "TCH p%08x %08x %08x %08x attn%08x rst%08x avdd%08x fw%08x if%08x L%u/%u %uHz",
        v[9], v[10], v[11], v[12], v[13], v[20], v[21], v[15], v[16], s.level, s.div, (unsigned)s.actualHz);
    snprintf(native_touch_rows[2], sizeof native_touch_rows[2],
        "TCH GT9966 d%u ia%x td%x die%02x %s %08x fr%u c%u %d,%d hid%u",
        s.tc.dummy_len, s.tc.ic_info_addr, s.tc.touch_data_addr, s.tc.ic_die_id,
        s.tc.stage ? s.tc.stage : "-", s.tc.detail,
        native_touch_frames, native_touch_contacts, native_touch_last_x, native_touch_last_y,
        native_touch_hid_reports);
    snprintf(native_touch_rows[3], sizeof native_touch_rows[3],
        "TCH xf rc%d n%u ev%08x gs%08x tx%08x rx%08x sm%d/%d/e%d pa%llx vdd%d a%05x drv%08x p%u dly%x",
        s.lastRc, s.lastLen, s.xIrq, s.xGeni, s.xTx, s.xRx, s.smmuSlot, s.smmuBank, s.smmuErr, (unsigned long long)s.dmaPhys,
        s.railRc, s.vddAddr, s.rscId, s.railPolls, s.delayCounters);
}

struct Stroke {int id, x0, y0, x1, y1, frames; uint64_t t0;};
Stroke strokes[TOUCH_SLOTS];
unsigned strokeCount;
uint32_t touchMs() {
    uint64_t f = 0; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return (uint32_t)(mach_absolute_time() / ((f ? f : 19200000) / 1000));
}
void trackStrokes(unsigned count, const int *ids, const int *xs, const int *ys) {
    const uint32_t now = touchMs();
    for (unsigned i = 0; i < count; ++i) {
        if (xs[i] < native_touch_extent[0]) native_touch_extent[0] = xs[i];
        if (xs[i] > native_touch_extent[1]) native_touch_extent[1] = xs[i];
        if (ys[i] < native_touch_extent[2]) native_touch_extent[2] = ys[i];
        if (ys[i] > native_touch_extent[3]) native_touch_extent[3] = ys[i];
        unsigned k = 0;
        while (k < strokeCount && strokes[k].id != ids[i]) ++k;
        if (k == strokeCount) {
            if (strokeCount == TOUCH_SLOTS) continue;
            strokes[strokeCount++] = {ids[i], xs[i], ys[i], xs[i], ys[i], 0, now};
        }
        strokes[k].x1 = xs[i]; strokes[k].y1 = ys[i]; ++strokes[k].frames;
    }
    for (unsigned k = 0; k < strokeCount;) {
        bool live = false;
        for (unsigned i = 0; i < count && !live; ++i) live = ids[i] == strokes[k].id;
        if (live) {++k; continue;}
        volatile int32_t *r = native_touch_strokes[native_touch_stroke_count & 15];
        r[0] = (int32_t)(uint32_t)strokes[k].t0; r[1] = (int32_t)(now - (uint32_t)strokes[k].t0);
        r[2] = strokes[k].x0; r[3] = strokes[k].y0; r[4] = strokes[k].x1; r[5] = strokes[k].y1; r[6] = strokes[k].frames;
        native_touch_stroke_count = native_touch_stroke_count + 1;
        strokes[k] = strokes[--strokeCount];
    }
}

static void (*gTouchSink)(void *);
static void *gTouchSinkContext;
// Default 5 (swap XY then flip X -> (32767 - y, x)): rotates 22680x24400 GT9966 panel 90 deg CW onto 2440x2268 landscape.
unsigned gFlip = 5u;

extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));

void publish(const struct gt9966_frame &frame) {
    int ids[TOUCH_SLOTS], xs[TOUCH_SLOTS], ys[TOUCH_SLOTS];
    unsigned count = 0;
    const bool panelOff = (&native_legacy_panel_off &&
                           __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0u);
    if (panelOff) {
        if (native_touch_count == 0) return;
    } else {
        for (unsigned id = 0; id < GT9966_MAX_CONTACTS && count < TOUCH_SLOTS; ++id) {
            const struct gt9966_contact &c = frame.contact[id];
            if (!c.active) continue;
            int x = c.x, y = c.y;
            if (gFlip & 4u) {const int t = x; x = y; y = t;}
            if (gFlip & 1u) x = 32767 - x;
            if (gFlip & 2u) y = 32767 - y;
            ids[count] = static_cast<int>(id) + 1;
            xs[count] = static_cast<int>((int64_t)x * (TB_HID_X_MAX - 1) / 32767);
            ys[count] = static_cast<int>((int64_t)y * (TB_HID_Y_MAX - 1) / 32767);
            ++count;
        }
    }
    trackStrokes(count, ids, xs, ys);
    native_touch_seq = native_touch_seq + 1;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_count = count;
    for (unsigned i = 0; i < count; ++i) {native_touch_xs[i] = xs[i]; native_touch_ys[i] = ys[i]; native_touch_ids[i] = ids[i];}
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = native_touch_seq + 1;
    native_touch_contacts = count;
    if (count) {native_touch_last_x = xs[0]; native_touch_last_y = ys[0];}
    if (void (*sink)(void *) = __atomic_load_n(&gTouchSink, __ATOMIC_ACQUIRE)) sink(gTouchSinkContext);
}

void releaseAll() {
    struct gt9966_frame none;
    memset(&none, 0, sizeof none);
    publish(none);
}

bool snapshot(Session &s) {
    mark(s, 1);
    if (!mapRegion(TB_GCC_BASE + 0x0000, 0x1000, s.gccLow) || !mapRegion(TB_GCC_BASE + 0x18000, 0x1000, s.gccS4) ||
        !mapRegion(TB_GCC_BASE + 0x23000, 0x1000, s.gccHalt) || !mapRegion(TB_GCC_BASE + 0x52000, 0x1000, s.gccVote) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_IRQ), 0x1000, s.tlmmIrq) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_RESET), 0x1000, s.tlmmReset) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_AVDD), 0x1000, s.tlmmAvdd) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_MISO), 4 * TB_GPIO_STRIDE, s.tlmmSpi)) {
        fail(1, -12);
        return false;
    }
    uint32_t *v = s.vals;
    v[0] = rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff);
    v[1] = rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff);
    v[2] = rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff);
    v[3] = rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff);
    v[4] = rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff);
    v[5] = rd32(s.gccS4.va, TB_HALT_S4 & 0xfff);
    v[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    v[7] = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_DFSR_CMD) & 0xfff);
    v[8] = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_CFG) & 0xfff);
    for (unsigned l = 0; l < TB_DFS_LEVELS; ++l) {
        uint32_t cfg = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_CFG(l)) & 0xfff);
        uint32_t m = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_M(l)) & 0xfff);
        uint32_t n = rd32(s.gccS4.va, (TB_S4_RCG + TB_RCG_PERF_N(l)) & 0xfff);
        s.levelHz[l] = tb_dfs_level_hz(cfg, m, n);
        if (l < 4) s.vals[24 + l] = cfg;
    }
    for (unsigned i = 0; i < 4; ++i) v[9 + i] = rd32(s.tlmmSpi.va, i * TB_GPIO_STRIDE);
    v[13] = rd32(s.tlmmIrq.va, 4) | rd32(s.tlmmIrq.va, 0) << 8;
    v[20] = rd32(s.tlmmReset.va, 4) | rd32(s.tlmmReset.va, 0) << 8;
    v[21] = rd32(s.tlmmAvdd.va, 4) | rd32(s.tlmmAvdd.va, 0) << 8;
    return true;
}

bool enable(Session &s) {
    mark(s, 2);
    wr32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(s.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    s.vals[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    wr32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff) | TB_VOTE_ALL);
    auto running = [](uint32_t cbcr) {return !(cbcr & TB_CBCR_CLK_OFF) || (cbcr & 2u);};
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = running(rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff)) && running(rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff)) &&
             !(rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccS4.va, TB_HALT_S4 & 0xfff) & TB_CBCR_CLK_OFF);
        if (!ok) IODelay(10);
    }
    s.vals[0] = rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff);
    s.vals[1] = rd32(s.gccHalt.va, TB_HALT_M_AHB & 0xfff);
    s.vals[2] = rd32(s.gccHalt.va, TB_HALT_S_AHB & 0xfff);
    s.vals[3] = rd32(s.gccHalt.va, TB_HALT_CORE & 0xfff);
    s.vals[4] = rd32(s.gccHalt.va, TB_HALT_CORE_2X & 0xfff);
    s.vals[5] = rd32(s.gccS4.va, TB_HALT_S4 & 0xfff);
    if (!ok) {fail(2, -110); return false;}
    const uint32_t cfg = tb_pin_cfg(TB_FUNC_QUP1_SE4, TB_DRIVE_6MA);
    for (unsigned i = 0; i < 4; ++i) wr32(s.tlmmSpi.va, i * TB_GPIO_STRIDE, cfg);
    for (unsigned i = 0; i < 4; ++i) s.vals[9 + i] = rd32(s.tlmmSpi.va, i * TB_GPIO_STRIDE);
    mark(s, 3);
    if (!mapRegion(TB_QUP_WRAPPER_BASE, 0x2000, s.wrapper) || !mapRegion(TB_SE_BASE, TB_SE_SIZE, s.se)) {fail(3, -12); return false;}
    s.spi.se = (struct geni_io){reinterpret_cast<void *>(s.se.va), ioRd, ioWr, ioDelayUs};
    s.spi.wrapper = (struct geni_io){reinterpret_cast<void *>(s.wrapper.va), ioRd, ioWr, ioDelayUs};
    mark(s, 31);
    int r = geni_spi_read_info(&s.spi);
    s.vals[14] = s.spi.info.qup_hw_version;
    s.vals[15] = s.spi.info.fw_revision;
    s.vals[16] = s.spi.info.if_disable;
    s.vals[17] = s.spi.info.hw_param0;
    if (r) {fail(3, r); return false;}
    return true;
}

bool prepareDma(Session &s) {
    mark(s, 41);
    s.dmaMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
                                                               2 * kDmaBytes, 0xfffffff000ULL);
    if (!s.dmaMem || s.dmaMem->prepare() != kIOReturnSuccess) {fail(41, -12); return false;}
    mark(s, 42);
    addr64_t seg_len = 0;
    s.dmaPhys = s.dmaMem->getPhysicalSegment(0, &seg_len);
    uint8_t *virt = static_cast<uint8_t *>(s.dmaMem->getBytesNoCopy());
    if (!virt || !s.dmaPhys || seg_len < 2 * kDmaBytes) {fail(42, -14); return false;}
    memset(virt, 0, 2 * kDmaBytes);
    cacheRange(virt, 2 * kDmaBytes, 1);
    if (!mapRegion(TB_APPS_SMMU_BASE, TB_APPS_SMMU_SIZE, s.smmu)) {fail(43, -12); return false;}
    mark(s, 43);
    AppsSmmuLock smmuGuard;
    if (!smmuGuard.ready()) {fail(43, -12); return false;}
    struct smmu_io io = {reinterpret_cast<void *>(s.smmu.va), smmuRd, smmuWr};
    struct smmu_plan plan = smmu_plan_bypass(&io, TB_QUP_SMMU_SID, s.dmaPhys, 2 * kDmaBytes);
    s.smmuSlot = static_cast<int>(plan.slot); s.smmuBank = static_cast<int>(plan.bank);
    if (plan.error) {s.smmuErr = smmuErrorCode(plan.error); fail(43, -100 - s.smmuErr); return false;}
    const char *e = smmu_configure_bypass(&io, &plan, TB_QUP_SMMU_SID);
    if (e) {s.smmuErr = smmuErrorCode(e); fail(44, -100 - s.smmuErr); return false;}
    s.spi.use_dma = 1;
    s.spi.dma.ctx = nullptr;
    s.spi.dma.clean = dmaClean;
    s.spi.dma.clean_inval = dmaCleanInval;
    s.spi.dma.inval = dmaInval;
    s.spi.dma.tx_virt = virt;
    s.spi.dma.rx_virt = virt + kDmaBytes;
    s.spi.dma.tx_phys = s.dmaPhys;
    s.spi.dma.rx_phys = s.dmaPhys + kDmaBytes;
    s.spi.dma.size = kDmaBytes;
    return true;
}

bool openBus(Session &s) {
    mark(s, 4);
    s.spi.poll_limit = 400000;
    s.spi.poll_only = 2;
    if (s.spi.info.fifo_disabled && !prepareDma(s)) return false;
    int r = geni_spi_init(&s.spi);
    if (r) {fail(4, r); return false;}
    return true;
}

bool configureClock(Session &s, unsigned hz) {
    struct tb_clock_choice choice = {};
    if (tb_choose_clock(s.levelHz, TB_DFS_LEVELS, s.spi.oversampling, hz, &choice)) {fail(5, -22); return false;}
    s.level = choice.level;
    s.div = choice.div;
    s.actualHz = choice.actual_hz;
    int r = geni_spi_set_clock(&s.spi, hz, static_cast<unsigned>(choice.sclk_hz), choice.level);
    if (r) {fail(5, r); return false;}
    r = geni_spi_setup(&s.spi, TB_SPI_MODE, 0);
    if (r) {fail(5, r); return false;}
    unsigned delay = 0;
    if (parseArgPair("touch-delay", "sheng-touch-delay", &delay, sizeof delay)) ioWr(s.spi.se.ctx, TB_SPI_DELAY_COUNTERS, delay & 0xfffff);
    s.delayCounters = ioRd(s.spi.se.ctx, TB_SPI_DELAY_COUNTERS);
    return true;
}

int railOn(Session &s) {
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(TB_CMD_DB_SIZE));
    if (!db) return -12;
    Region window;
    if (!mapRegion(TB_CMD_DB, TB_CMD_DB_SIZE, window)) {IOFreeData(db, TB_CMD_DB_SIZE); return -12;}
    for (uint32_t i = 0; i < TB_CMD_DB_SIZE; i += 4) {const uint32_t w = rd32(window.va, i); memcpy(db + i, &w, 4);}
    window.keep.reset();
    QcomRpmhResource vdd = {};
    const int found = qcom_cmd_db_find(db, TB_CMD_DB_SIZE, TB_VDD_RESOURCE, &vdd);
    IOFreeData(db, TB_CMD_DB_SIZE);
    if (found) return -2;
    s.vddAddr = vdd.address;
    if (!mapRegion(TB_RSC_DRV2, 0x10000, s.rsc)) return -12;
    s.rscId = rd32(s.rsc.va, 0);
    const QcomRscLayout layout = qcom_rsc_layout(s.rscId);
    const uint32_t tcs = TB_RSC_TCS + layout.tcs_stride * TB_RSC_TOUCH_TCS;
    if (!rd32(s.rsc.va, tcs + layout.status) || rd32(s.rsc.va, tcs + layout.control) || rd32(s.rsc.va, tcs + layout.cmd_enable))
        return -16;
    const uint32_t addresses[3] = {vdd.address + TB_VRM_VOLTAGE, vdd.address + TB_VRM_MODE, vdd.address + TB_VRM_ENABLE};
    const uint32_t values[3] = {TB_VDD_MV, TB_VRM_MODE_HPM, 1};
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&layout, TB_RSC_TOUCH_TCS, addresses, values, 3, writes, 16);
    if (!n) return -22;
    for (unsigned i = 0; i < n; ++i) wr32(s.rsc.va, TB_RSC_TCS + writes[i].offset, writes[i].value);
    IODelay(100);
    bool idle = false;
    for (unsigned i = 0; i < 1000 && !idle; ++i) {
        idle = rd32(s.rsc.va, tcs + layout.status) != 0;
        s.railPolls = i;
        if (!idle) IODelay(100);
    }
    const unsigned m = qcom_rpmh_finish(&layout, TB_RSC_TOUCH_TCS, writes, 16);
    for (unsigned i = 0; i < m; ++i) wr32(s.rsc.va, TB_RSC_TCS + writes[i].offset, writes[i].value);
    return idle ? 0 : -110;
}

void pinOut(const Region &pin, unsigned high) {
    wr32(pin.va, 4, high ? 2u : 0u);
    wr32(pin.va, 0, tb_gpio_cfg(0, TB_DRIVE_8MA, 1));
}

bool powerUp(Session &s) {
    mark(s, 6);
    wr32(s.tlmmIrq.va, 0, tb_gpio_cfg(3, TB_DRIVE_8MA, 0));
    pinOut(s.tlmmReset, 0);
    unsigned rail = 1;
    parseArgPair("touch-rail", "sheng-touch-rail", &rail, sizeof rail);
    s.railRc = rail ? railOn(s) : 0;
    IOLog("[gt9966] rail ldob4 rc=%d addr=0x%x polls=%u\n", s.railRc, s.vddAddr, s.railPolls);
    if (s.railRc) {fail(6, s.railRc); return false;}
    pinOut(s.tlmmAvdd, 1);
    IOSleep(TB_POWER_DELAY_MS);
    IOSleep(TB_RESET_ACTIVE_MS);
    pinOut(s.tlmmReset, 1);
    IOSleep(TB_RESET_DELAY_MS);
    s.vals[13] = rd32(s.tlmmIrq.va, 4) | rd32(s.tlmmIrq.va, 0) << 8;
    s.vals[20] = rd32(s.tlmmReset.va, 4) | rd32(s.tlmmReset.va, 0) << 8;
    s.vals[21] = rd32(s.tlmmAvdd.va, 4) | rd32(s.tlmmAvdd.va, 0) << 8;
    unsigned waited = 0;
    while ((rd32(s.tlmmIrq.va, 4) & 1) && waited < 300) {IOSleep(5); waited += 5;}
    native_touch_gt9966[6] = waited;
    return true;
}

bool startController(Session &s) {
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        mark(s, 7);
        s.tc.bus = (struct gt9966_bus){&s, gtBusXfer, gtSleep};
        s.tc.max_x = TB_GT9966_MAX_X;
        s.tc.max_y = TB_GT9966_MAX_Y;
        const int rc = gt9966_start(&s.tc);
        native_touch_gt9966[7] = (uint32_t)s.tc.max_x << 16 | s.tc.max_y;
        IOLog("[gt9966] start try=%u rc=%d stage=%s confirm=%u dummy=%u info=0x%x(len=%u) td=0x%x die=0x%02x ver=0x%02x cfg=0x%x detail=0x%x\n",
              attempt, rc, s.tc.stage ? s.tc.stage : "-", s.tc.confirm_ok, s.tc.dummy_len,
              s.tc.ic_info_addr, s.tc.ic_info_len, s.tc.touch_data_addr,
              s.tc.ic_die_id, s.tc.ic_version_id, s.tc.config_id, s.tc.detail);
        if (!rc) return true;
        native_touch_gt9966[5] = (uint32_t)rc;
        if (attempt) {fail(7, rc); return false;}
        pinOut(s.tlmmReset, 0);
        IOSleep(TB_RESET_ACTIVE_MS);
        pinOut(s.tlmmReset, 1);
        IOSleep(TB_RESET_DELAY_MS);
    }
    return false;
}
}  // namespace

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" int armcpu_spi_share(uint32_t, void (*)(void *), void *) __attribute__((weak_import));
static volatile uint32_t gTouchIrqEvents;
static volatile uint32_t *gTouchPin;

extern "C" void native_touch_set_sink(void (*sink)(void *), void *context) {gTouchSinkContext = context; __atomic_store_n(&gTouchSink, sink, __ATOMIC_RELEASE);}
extern "C" const touch_trace_row *sheng_touch_trace_freeze(uint32_t *total) {if (total) *total = 0; return nullptr;}

static void touchIrq(void *) {
    if (!(gTouchPin[0xc / 4] & 1)) {native_touch_irq_stats[2] = native_touch_irq_stats[2] + 1; return;}
    gTouchPin[0xc / 4] = 0;
    native_touch_irq_stats[1] = native_touch_irq_stats[1] + 1;
    __atomic_fetch_add(&gTouchIrqEvents, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gTouchIrqEvents);
}

static bool armTouchIrq(Session &s) {
    gTouchPin = reinterpret_cast<volatile uint32_t *>(s.tlmmIrq.va);
    uint32_t cfg = gTouchPin[0x8 / 4];
    cfg &= ~((7u << 5) | (3u << 2) | (1u << 1) | 1u);
    cfg |= (3u << 5) | (2u << 2) | (1u << 1) | (1u << 4);
    gTouchPin[0x8 / 4] = cfg;
    gTouchPin[0xc / 4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    if (!armcpu_spi_share && !armcpu_spi_attach) {native_touch_irq_stats[0] = 2; native_touch_irq_stats[3] = 0xffff; return false;}
    const int rc = armcpu_spi_share ? armcpu_spi_share(32 + 208, touchIrq, nullptr) :
        armcpu_spi_attach(32 + 208, false, touchIrq, nullptr, nullptr, nullptr);
    native_touch_irq_stats[3] = (uint32_t)rc;
    if (rc) {native_touch_irq_stats[0] = 2; return false;}
    gTouchPin[0x8 / 4] = cfg | 1u;
    native_touch_irq_stats[0] = 1;
    return true;
}

static void touchThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "gt9966-touch");
    Session *s = static_cast<Session *>(IOMallocType(Session));
    if (!s) {fail(0, -12); return;}
    bzero(s, sizeof *s);
    s->loopRc = 99;
    s->railRc = 99;
    unsigned stage = native_touch_stage_req, hz = TB_SPI_DEFAULT_HZ;
    parseArgPair("touch-hz", "sheng-touch-hz", &hz, sizeof hz);
    if (hz < 100000 || hz > TB_SPI_MAX_HZ) hz = TB_SPI_DEFAULT_HZ;
    parseArgPair("touch-flip", "sheng-touch-flip", &gFlip, sizeof gFlip);
    do {
        if (!snapshot(*s)) break;
        native_touch_stage_done = 1;
        rows(*s);
        if (stage < 2) break;
        if (!enable(*s)) break;
        native_touch_stage_done = 2;
        rows(*s);
        if (stage < 3) break;
        if (!openBus(*s) || !configureClock(*s, hz)) break;
        {
            static const uint8_t pattern[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
            uint8_t rx[8] = {};
            geni_spi_setup(&s->spi, GENI_SPI_LOOP, 0);
            s->loopRc = geni_spi_transfer(&s->spi, pattern, rx, sizeof pattern, 0);
            for (unsigned k = 0; k < 8; ++k) s->loopRx[k] = rx[k];
            IOLog("[gt9966] loopback rc=%d rx=%02x%02x%02x%02x%02x%02x%02x%02x hz=%u\n",
                  s->loopRc, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7], (unsigned)s->actualHz);
            geni_spi_setup(&s->spi, TB_SPI_MODE, 0);
            s->ringN = 0;
            rows(*s);
        }
        if (!powerUp(*s) || !startController(*s)) {rows(*s); break;}
        native_touch_stage_done = 3;
        rows(*s);
        if (stage < 4) break;
        mark(*s, 11);
        unsigned pollOnly = 0;
        parseArgPair("touch-poll", "sheng-touch-poll", &pollOnly, sizeof pollOnly);
        const bool irqArmed = !pollOnly && armTouchIrq(*s);
        IOLog("[gt9966] ready irq=%u status=%x pollOnly=%u flip=%u\n",
              irqArmed ? 1u : 0u, native_touch_irq_stats[3], pollOnly, gFlip);
        uint32_t seen = gTouchIrqEvents;
        bool down = false;
        unsigned rowTick = 0, failures = 0;
        bool loggedFirst = false;
        for (;;) {
            native_touch_loop_step = 1;
            bool wokeByIrq = false;
            if (irqArmed) {
                assert_wait_timeout((event_t)&gTouchIrqEvents, THREAD_UNINT, down ? 16 : 100, kMillisecondScale);
                const uint32_t cur = __atomic_load_n(&gTouchIrqEvents, __ATOMIC_ACQUIRE);
                if (cur != seen) clear_wait(current_thread(), THREAD_AWAKENED);
                else thread_block(THREAD_CONTINUE_NULL);
                const uint32_t after = __atomic_load_n(&gTouchIrqEvents, __ATOMIC_ACQUIRE);
                wokeByIrq = (after != seen);
                seen = after;
            } else {
                IOSleep(8);
            }
            native_touch_cost[0] = native_touch_cost[0] + 1;
            if (irqArmed && !wokeByIrq && !down && !pollOnly && (rd32(s->tlmmIrq.va, 4) & 1)) continue;
            for (unsigned n = 0; n < 8; ++n) {
                if (n > 0) {
                    const uint32_t nowIrq = __atomic_load_n(&gTouchIrqEvents, __ATOMIC_ACQUIRE);
                    const bool irqPending = (nowIrq != seen);
                    if (irqPending) seen = nowIrq;
                    if (!irqPending && (rd32(s->tlmmIrq.va, 4) & 1)) break;
                }
                native_touch_loop_step = 2;
                struct gt9966_frame frame;
                const int rc = gt9966_poll(&s->tc, &frame);
                native_touch_gt9966[0] = native_touch_gt9966[0] + 1;
                native_touch_cost[4] = native_touch_cost[4] + 1;
                if (rc == 1) {
                    native_touch_loop_step = 3;
                    native_touch_gt9966[1] = native_touch_gt9966[1] + 1;
                    native_touch_frames = native_touch_frames + 1;
                    native_touch_valid = native_touch_valid + 1;
                    native_touch_cost[5] = native_touch_cost[5] + 1;
                    publish(frame);
                    if (!loggedFirst && native_touch_count > 0) {
                        loggedFirst = true;
                        IOLog("[gt9966] first contact count=%u xy=(%d,%d)\n",
                              native_touch_count, native_touch_last_x, native_touch_last_y);
                    }
                    down = native_touch_count != 0;
                    failures = 0;
                    continue;
                }
                if (rc == 0) {native_touch_gt9966[2] = native_touch_gt9966[2] + 1; break;}
                native_touch_gt9966[5] = (uint32_t)rc;
                if (down) {releaseAll(); down = false;}
                if (rc == GT9966_ERR_CONNRESET && startController(*s)) {
                    native_touch_gt9966[3] = native_touch_gt9966[3] + 1;
                    break;
                }
                native_touch_gt9966[4] = native_touch_gt9966[4] + 1;
                ++failures;
                IOSleep(20);
                break;
            }
            if (failures >= 20) {fail(11, (int)native_touch_gt9966[5]); break;}
            if ((++rowTick & 63) == 0) rows(*s);
        }
    } while (0);
    rows(*s);
}

extern "C" void native_touch_probe(void) {
    unsigned stage = 0;
    if (!parseArgPair("touch", "sheng-touch", &stage, sizeof stage) || stage < 1 || native_touch_stage_req) return;
    if (stage > 4) stage = 4;
    native_touch_stage_req = stage;
    thread_t thread = nullptr;
    if (kernel_thread_start(touchThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_touch_error = -12;
}
