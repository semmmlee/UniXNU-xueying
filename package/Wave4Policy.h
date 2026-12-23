// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace wave4 {
struct Cell {
    unsigned soc, mv, deciKelvin;
    int ma;
    bool valid() const {
        return soc <= 100 && mv >= 2500 && mv <= 4700 &&
               deciKelvin >= 2431 && deciKelvin <= 3531 && ma >= -15000 && ma <= 15000;
    }
    bool canSource() const {
        return valid() && soc > 15 && mv >= 3400 && deciKelvin >= 2731 && deciKelvin <= 3181;
    }
};
inline unsigned weighted(unsigned main, unsigned sub) {
    return (main * 69 + sub * 31 + 50) / 100;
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
