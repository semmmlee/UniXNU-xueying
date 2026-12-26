// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// SM8550-AB full performance limits with smooth thermal hysteresis. Only reduce existing votes,
// never bypass HW LMh or request a higher minimum. Temperatures in mC, CPU LUT values in kHz.
// ThermalPolicy.h active domain caps (98/100 C), HW LMh, and DDR 90 C limits remain active.
struct OpenCooling {
    unsigned tier = 0;
    void update(int mc, bool fresh) {
        if (!fresh || mc < -40000) {
            if (tier < 2) tier = 2;
            return;
        }
        if (mc >= 96000 || (tier == 3 && mc >= 90000)) tier = 3;
        else if (mc >= 91000 || (tier >= 2 && mc >= 85000)) tier = 2;
        else if (mc >= 85000 || (tier >= 1 && mc >= 79000)) tier = 1;
        else tier = 0;
    }
    unsigned cpuKHz() const {
        return tier == 3 ? 1555200u : tier == 2 ? 2054400u : tier == 1 ? 2476800u : 2803200u;
    }
    // Exact SM8550 19.2 MHz LUT-aligned per-domain ceilings:
    // - d0 (3x Cortex-A510, own rail): 2016.0 / 1785.6 / 1555.2 / 1555.2 MHz.
    // - d1 (4x A715/A710): 2803.2 / 2476.8 / 2054.4 / 1555.2 MHz.
    // - d2 (1x Cortex-X3): 3187.2 / 2803.2 / 2323.2 / 1555.2 MHz.
    unsigned cpuKHz(unsigned domain) const {
        const unsigned cap = cpuKHz();
        if (domain == 0u) {
            if (tier == 0u) return 2016000u;
            if (tier == 1u) return 1785600u;
            return 1555200u;
        }
        if (domain == 2u) {
            if (tier == 0u) return 3187200u;
            if (tier == 1u) return 2803200u;
            if (tier == 2u) return 2323200u;
            return 1555200u;
        }
        return cap;
    }
    unsigned gpuLevel(unsigned requested) const {
        // Tier 0: L8 (680 MHz), Tier 1: L6 (550 MHz), Tier 2: L4 (401 MHz), Tier 3: L2 (295 MHz).
        const unsigned maxLevel = tier == 0u ? 8u : tier == 1u ? 6u : tier == 2u ? 4u : 2u;
        return requested < maxLevel ? requested : maxLevel;
    }
};
