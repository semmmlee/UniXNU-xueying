// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace wave4 {
// CPH2551 active pinctrl for I2C hub SE2. Preserve unrelated TLMM bits,
// never take a pin with another function or an actively driven GPIO.
constexpr uint32_t fsaPinMask = (1u << 13) | 0x3ffu;
constexpr uint32_t fsaPinActive = (1u << 13) | (1u << 2) | 3u;
inline bool fsaPinAvailable(uint32_t ctl) {
    unsigned function = (ctl >> 2) & 15u;
    return function == 1 || (!function && !(ctl & (1u << 9)));
}
inline bool fsaXoClock(uint32_t cfg) {
    // RCG2 CFG: TCXO parent, bypass or divide by one, no fractional mode.
    return !(cfg & 0x3700u) && (cfg & 31u) <= 1u;
}
struct Cell {
    unsigned soc, mv, deciKelvin;
    int ma;
    unsigned remMah = 0, fullMah = 0;
    bool valid() const {
        return soc <= 100 && mv >= 2500 && mv <= 4700 &&
               deciKelvin >= 2431 && deciKelvin <= 3531 && ma >= -15000 && ma <= 15000;
    }
    bool canSource() const {
        return valid() && soc > 15 && mv >= 3400 && deciKelvin >= 2731 && deciKelvin <= 3181;
    }
};
constexpr unsigned kDesignMah = 4805u;
inline unsigned weighted(unsigned main, unsigned sub) {
    return (main * 69 + sub * 31 + 50) / 100;
}
inline int tempCentiC(unsigned maxDeciKelvin) {
    return ((int)maxDeciKelvin - 2731) * 10;
}
inline unsigned combinedSoc(const Cell &a, bool hasA, const Cell &b, bool hasB) {
    return (hasA && hasB) ? weighted(a.soc, b.soc) : (hasA ? a.soc : b.soc);
}
inline unsigned combinedMv(const Cell &a, bool hasA, const Cell &b, bool hasB) {
    return (hasA && hasB) ? weighted(a.mv, b.mv) : (hasA ? a.mv : b.mv);
}
inline void combinedMah(const Cell &a, bool hasA, const Cell &b, bool hasB, unsigned soc,
                        unsigned &remOut, unsigned &fullOut) {
    if (hasA && hasB && a.fullMah >= 300u && b.fullMah >= 300u &&
        a.fullMah <= 6000u && b.fullMah <= 6000u &&
        a.remMah <= a.fullMah + 200u && b.remMah <= b.fullMah + 200u) {
        fullOut = a.fullMah + b.fullMah;
        remOut = a.remMah + b.remMah;
        if (remOut > fullOut) remOut = fullOut;
    } else {
        fullOut = kDesignMah;
        remOut = (kDesignMah * soc + 50u) / 100u;
    }
}
inline int estimateTimeMinutes(bool charging, unsigned remMah, unsigned fullMah, int ma) {
    if (charging && ma > 50 && fullMah > remMah) {
        unsigned m = ((fullMah - remMah) * 60u) / (unsigned)ma;
        return (int)(m < 1u ? 1u : (m > 6000u ? 6000u : m));
    }
    if (!charging && ma < -50 && remMah > 0u) {
        unsigned m = (remMah * 60u) / (unsigned)(-ma);
        return (int)(m < 1u ? 1u : (m > 6000u ? 6000u : m));
    }
    return 0xffff;
}
inline bool sourcePort(uint32_t status) {
    // UCSI connector status: attached, local source, USB, partner UFP or cable/UFP.
    unsigned partner = status >> 29;
    return ((status >> 19) & 7u) == 7 && (partner == 2 || partner == 4);
}
inline bool allowBoost(bool requested, bool gaugesSafe, bool statusValid, uint32_t status) {
    return requested && gaugesSafe && statusValid && sourcePort(status);
}
constexpr uint32_t charger = 32778, ucsi = 32779, alt = 32780;
constexpr unsigned apEnable = 17, regulator = 24;
struct Request {
    uint32_t owner, type, opcode, battery, property, value;
};
inline Request usbProperty(bool write, uint32_t prop, bool on) {
    return {charger, 1, write ? 0x33u : 0x32u, 0, prop, on ? 1u : 0u};
}
static_assert(sizeof(Request) == 24, "BC_USB_STATUS request");
}
