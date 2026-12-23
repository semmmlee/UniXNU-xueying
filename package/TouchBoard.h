// SPDX-License-Identifier: BSD-2-Clause-Patent
// OnePlus Open (CPH2551 / xueying, SM8550) inner Goodix GT9966 touchscreen board facts and pure helpers.
// Verified against live CPH2551_16.0.5.1301(EX01) DTB (xueying_live.dtb) and SM8550 reference boards.
#ifndef XUEYING_TOUCH_BOARD_H
#define XUEYING_TOUCH_BOARD_H
#include <stdint.h>

// xueying_live.dtb: /soc/qcom,qupv3_1_geni_se@ac0000/spi@a90000/goodix_gt9966@0
#define TB_QUP_WRAPPER_BASE 0x00ac0000ULL
#define TB_SE_BASE 0x00a90000ULL
#define TB_SE_SIZE 0x4000ULL
#define TB_QUP_SMMU_SID 0xa3
#define TB_APPS_SMMU_BASE 0x15000000ULL
#define TB_APPS_SMMU_SIZE 0xd0000ULL

// GCC SM8550 QUP1 SE4 clock tree
#define TB_GCC_BASE 0x00100000ULL
#define TB_GCC_VOTE_ENABLE 0x52008
#define TB_GCC_GPLL0_ENABLE 0x52018
#define TB_GCC_GPLL0_MODE 0x0
#define TB_VOTE_WRAP1_CORE_2X (1u<<18)
#define TB_VOTE_WRAP1_CORE (1u<<19)
#define TB_VOTE_WRAP1_M_AHB (1u<<20)
#define TB_VOTE_WRAP1_S_AHB (1u<<21)
#define TB_VOTE_WRAP1_S4 (1u<<26)
#define TB_VOTE_ALL (TB_VOTE_WRAP1_CORE_2X|TB_VOTE_WRAP1_CORE|TB_VOTE_WRAP1_M_AHB|TB_VOTE_WRAP1_S_AHB|TB_VOTE_WRAP1_S4)
#define TB_HALT_CORE_2X 0x23294
#define TB_HALT_CORE 0x23284
#define TB_HALT_M_AHB 0x2327c
#define TB_HALT_S_AHB 0x23280
#define TB_HALT_S4 0x184e4
#define TB_CBCR_CLK_OFF (1u<<31)
#define TB_S4_RCG 0x184f0
#define TB_RCG_CMD 0x0
#define TB_RCG_CFG 0x4
#define TB_RCG_DFSR_CMD 0x14
#define TB_RCG_PERF_CFG(l) (0x1c+4*(l))
#define TB_RCG_PERF_M(l) (0x5c+4*(l))
#define TB_RCG_PERF_N(l) (0x9c+4*(l))
#define TB_DFS_LEVELS 8

// TLMM (pinctrl@f100000)
#define TB_TLMM_BASE 0x0f100000ULL
#define TB_GPIO_STRIDE 0x1000
#define TB_GPIO_SPI_MISO 44
#define TB_GPIO_SPI_MOSI 45
#define TB_GPIO_SPI_CLK 46
#define TB_GPIO_SPI_CS 47
#define TB_GPIO_IRQ 25      // irq-gpio = <&tlmm 25 0x2002> (falling edge)
#define TB_GPIO_RESET 24    // reset-gpio = <&tlmm 24 0x1>
#define TB_GPIO_AVDD 10     // enable2v8_gpio = <&tlmm 10 0x1>
#define TB_FUNC_QUP1_SE4 1
#define TB_DRIVE_6MA 2
#define TB_DRIVE_8MA 3

// xueying_live.dtb goodix_gt9966@0: spi-max-frequency = <0xb71b00> (12 MHz), mode 0.
#define TB_SPI_MODE 0
#define TB_SPI_DEFAULT_HZ 8000000u
#define TB_SPI_MAX_HZ 12000000u

// Goodix Berlin power-on & reset sequence timing (ms).
#define TB_POWER_DELAY_MS 20
#define TB_RESET_ACTIVE_MS 10
#define TB_RESET_DELAY_MS 120

// vcc_1v8-supply = ldob4 (PM8550 LDO 4, 1800 mV) via Apps RSC DRV 2 TCS 2.
#define TB_VDD_RESOURCE "ldob4"
#define TB_VDD_MV 1800
#define TB_RSC_DRV2 0x17a20000ULL
#define TB_RSC_TCS 0xd00
#define TB_RSC_TOUCH_TCS 2
#define TB_CMD_DB 0x81c60000ULL
#define TB_CMD_DB_SIZE 0x20000
#define TB_VRM_VOLTAGE 0x0
#define TB_VRM_ENABLE 0x4
#define TB_VRM_MODE 0x8
#define TB_VRM_MODE_HPM 7
#define TB_SPI_DELAY_COUNTERS 0x278

// xueying_live.dtb: touchpanel,panel-coords = <22680 24400> (display 2268 x 2440).
#define TB_GT9966_MAX_X 22680u
#define TB_GT9966_MAX_Y 24400u
// ShengHidInput normalizes published coordinates against 30480 x 20320.
#define TB_HID_X_MAX 30480
#define TB_HID_Y_MAX 20320

static inline uint32_t tb_gpio_cfg(unsigned pull, unsigned drive_code, unsigned output) {
    return (pull&3u)|(drive_code&7u)<<6|(output?1u<<9:0u);
}
static inline uint32_t tb_pin_cfg(unsigned func, unsigned drive_code) {return (func&15u)<<2|(drive_code&7u)<<6;}
static inline uint32_t tb_tlmm_ctl(unsigned gpio) {return (uint32_t)gpio*TB_GPIO_STRIDE;}
static inline uint64_t tb_src_hz(unsigned sel) {return sel==0?19200000ULL:sel==1?600000000ULL:sel==6?300000000ULL:0;}
static inline uint64_t tb_calc_rate(uint64_t prate, uint32_t m, uint32_t n, unsigned mode, unsigned hid) {
    if (hid) {prate*=2;prate/=hid+1;}
    if (mode && n) {prate*=m;prate/=n;}
    return prate;
}
static inline uint64_t tb_dfs_level_hz(uint32_t cfg, uint32_t mreg, uint32_t nreg) {
    unsigned src=(cfg>>8)&7,mode=(cfg>>12)&3,hid=cfg&0x1f;
    uint32_t m=0,n=0;
    if (mode) {m=mreg&0xffff;n=((~nreg)&0xffff)+m;}
    return tb_calc_rate(tb_src_hz(src),m,n,mode,hid);
}
struct tb_clock_choice {unsigned level, div;uint64_t sclk_hz, actual_hz;};
static inline int tb_choose_clock(const uint64_t *level_hz, unsigned n, unsigned os, unsigned target, struct tb_clock_choice *out) {
    int found=0;
    for (unsigned l=0;l<n;++l) {
        uint64_t f=level_hz[l];if (!f) continue;
        uint64_t d=((f+(uint64_t)os*target-1)/((uint64_t)os*target));if (d<1) d=1;if (d>0xfff) continue;
        uint64_t actual=f/(os*d);if (actual>target) continue;
        if (!found || actual>out->actual_hz || (actual==out->actual_hz && d<out->div)) {
            out->level=l;out->div=(unsigned)d;out->sclk_hz=f;out->actual_hz=actual;found=1;
        }
    }
    return found?0:-1;
}
#endif
