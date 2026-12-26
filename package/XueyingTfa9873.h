/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Hardware facts and calibrated B0 (0x0B73) 4-slot 6.144 MHz TDM register sequence
 * for the three NXP TFA9873 speaker amplifiers on OnePlus Open (CPH2551 / xueying).
 * Verified live against OpenAudio v1.0.0.39 (0x36 top-right is 180-deg phase inverted). */
#ifndef XUEYING_TFA9873_H
#define XUEYING_TFA9873_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define TFA9873_COUNT 3u
#define TFA9873_REV_B0 0x0B73u

/* QUPv3 SE6 I2C (0x00A98000), GPIO 48 SDA / 49 SCL, resets GPIO 50/56/173, TDM1 GPIO 121..124. */
#define TFA9873_SE6_PA          0x00A98000ULL
#define TFA9873_GCC_VOTE_REG    0x52008u
#define TFA9873_GCC_VOTE_BITS   ((1u << 19) | (1u << 20) | (1u << 21) | (1u << 28))
#define TFA9873_HALT_S6         0x18754u
#define TFA9873_HALT_M_AHB      0x2327Cu
#define TFA9873_HALT_CORE       0x23284u
#define TFA9873_CLK_CFG_VAL     0x71u
#define TFA9873_SCL_COUNTERS    0x00A02C1Au
#define TFA9873_GPIO_SDA        48u
#define TFA9873_GPIO_SCL        49u
#define TFA9873_GPIO_SDA_CFG    0x0Bu
#define TFA9873_GPIO_SCL_CFG    0x07u
#define TFA9873_GPIO_TDM_CFG    0xC4u

#define TFA9873_REG_SYSCTRL     0x00u
#define TFA9873_REG_SYSRDY      0x01u
#define TFA9873_REG_AUDFS       0x02u
#define TFA9873_REG_REV         0x03u
#define TFA9873_REG_KEY_ACCESS  0x0Fu
#define TFA9873_REG_STAT0       0x10u
#define TFA9873_REG_STAT1       0x11u
#define TFA9873_REG_MANSTATE    0x14u
#define TFA9873_REG_TDM_CFG0    0x20u
#define TFA9873_REG_TDM_CFG1    0x21u
#define TFA9873_REG_TDM_CFG2    0x22u
#define TFA9873_REG_TDM_CFG3    0x23u
#define TFA9873_REG_TDM_SLOT    0x26u
#define TFA9873_REG_IPM_CFG     0x61u
#define TFA9873_REG_KEY1        0xA0u
#define TFA9873_REG_KEY2        0xA1u
#define TFA9873_REG_KEY_SEED    0xFBu

#define TFA9873_SYSCTRL_PWDN        0x4289u
#define TFA9873_SYSCTRL_ON_NOBOOST  0x4288u
#define TFA9873_SYSCTRL_ON_BOOST    0x4298u

typedef struct { uint8_t reg; uint16_t val; } TfaWrite;
typedef struct { uint8_t reg; uint16_t mask, val; } TfaRmw;

/* 0x34 Top-Left (Slot 0, +L), 0x35 Bottom (Slot 1, +R), 0x36 Top-Right (Slot 2, -L). */
static const uint8_t kTfaAddrs[TFA9873_COUNT] = { 0x34u, 0x35u, 0x36u };
static const uint8_t kTfaSlots[TFA9873_COUNT] = { 0u, 1u, 2u };
static const uint16_t kTfaResetGpios[TFA9873_COUNT] = { 50u, 56u, 173u };
static const uint16_t kTfaTdmGpios[4] = { 121u, 122u, 123u, 124u };

/* Goodix tfa9873_specific() rev 0x0B73 optimal table + xueying DCMCC=9 + disable_idle_power_mode=1. */
static const TfaWrite kTfaOptimalWrites[] = {
    { 0x02u, 0x0628u }, /* AUDFS=8 (48 kHz), FRACTDEL=49, INPLEV=0 */
    { 0x61u, 0x1183u }, /* disable_idle_power_mode=1 (AMPS=1/SWS=1 always) */
    { 0x63u, 0x005Au },
    { 0x6Fu, 0x0082u }, /* enbl_cursense_comp=0 */
    { 0x70u, 0xA3E9u }, /* DCMCC=9, DCIE=1 adaptive boost */
    { 0x71u, 0x107Eu }, /* bst_slope=1 */
    { 0x73u, 0x0187u }, /* ref_bst_irefdist_set_ctrl=3 */
    { 0x83u, 0x071Cu },
    { 0x85u, 0x0380u }, /* cs_classd_tran_skip=0 */
    { 0xD5u, 0x004Du },
};

/* Exact xueying 4-slot 6.144 MHz SHORT-sync TDM + falling-edge BCLK center-eye sampling + boost calibration. */
static const TfaRmw kTfaCalibRmw[] = {
    { 0x04u, 0x0100u, 0x0000u }, /* FSSYNCEN=0 */
    { 0x21u, 0x01F0u, 0x01F0u }, /* TDMSLLN=31 (32-bit), keep TDMDEL=1 TDMADJ=1 */
    { 0x22u, 0x007Cu, 0x007Cu }, /* TDMSSIZE=31 (32-bit -> 0x047C) */
    { 0x52u, 0x0010u, 0x0000u }, /* BYHWCLIP=0 (hardware clipper ON) */
    { 0x54u, 0x0C00u, 0x0C00u }, /* ref_amp_irefdist_set_ctrl=3 */
    { 0x59u, 0x0001u, 0x0000u }, /* sel_pwm_freq=0 */
    { 0x5Fu, 0x03C0u, 0x00C0u }, /* TDMSPKG=3 (+2.4 dB trim for ~9.7 V boost rail) */
    { 0x60u, 0xC000u, 0x0000u }, /* IPM=0 */
    { 0x62u, 0xC000u, 0x4000u }, /* LNMODE=1 (speaker high-gain mode) */
    { 0x64u, 0xC000u, 0x4000u }, /* LPM1MODE=1 (disable LPM1 switching) */
    { 0x65u, 0x003Fu, 0x0001u }, /* lpm1_threshold_lvl=1 */
    { 0x74u, 0x01F0u, 0x00A0u }, /* boost_trip_lvl_1st=10 */
    { 0x75u, 0x1F00u, 0x1000u }, /* boost_trip_lvl_track=16 */
    { 0x76u, 0x7E00u, 0x5E00u }, /* DCVOS=47 (~9.7 V adaptive boost ceiling) */
    { 0x87u, 0x0200u, 0x0000u }, /* enbl_dc_filter=0 */
    { 0xB1u, 0x0200u, 0x0000u }, /* ext_temp_sel=0 */
    { 0xF9u, 0x0002u, 0x0002u }, /* mtp_pll_lut_sel=1 (Key 2 protected) */
};

static inline uint16_t tfa9873_be16_decode(uint32_t rx_word) {
    return (uint16_t)(((rx_word & 0xFFu) << 8) | ((rx_word >> 8) & 0xFFu));
}

static inline void tfa9873_be16_encode(uint8_t reg, uint16_t val, uint8_t out[3]) {
    out[0] = reg;
    out[1] = (uint8_t)(val >> 8);
    out[2] = (uint8_t)(val & 0xFFu);
}

static inline int tfa9873_is_pwdn(uint16_t r14) {
    return (r14 & 0x0078u) == 0u;
}

static inline int tfa9873_is_locked(uint16_t r10, uint16_t r11, uint16_t r14) {
    return ((r10 & 0x0040u) == 0x0040u) &&
           ((r11 & 0x6040u) == 0x6040u) &&
           ((r14 & 0x0078u) == 0x0048u);
}

static inline int tfa9873_needs_reinit(uint16_t r10, uint16_t r20, uint16_t r22, uint16_t r61) {
    return (r10 & 1u) || (r20 != 0x40C7u) || (r22 != 0x047Cu) || (r61 != 0x1183u);
}

#ifdef __cplusplus
}
#endif
#endif
