// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Open bring-up limits. Only reduce existing votes, never bypass LMH or
// request a higher minimum. Temperatures in mC, CPU LUT values in kHz.
struct OpenCooling {
    unsigned tier = 0;
    void update(int mc, bool fresh) {
        if (!fresh || mc < -40000) {
            if (tier < 2) tier = 2;
            return;
        }
        if (mc >= 89000 || (tier == 3 && mc >= 83000)) tier = 3;
        else if (mc >= 83000 || (tier >= 2 && mc >= 77000)) tier = 2;
        else if (mc >= 76000 || (tier >= 1 && mc >= 70000)) tier = 1;
        else tier = 0;
    }
    unsigned cpuKHz() const {
        return tier == 3 ? 1209600u : tier == 2 ? 1670400u : tier == 1 ? 2188800u : 2707200u;
    }
    // Exact SM8550 19.2 MHz LUT-aligned per-domain ceilings:
    // - d0 (3x Cortex-A510, own rail): 1785.6 MHz at tier 0, 1555.2 MHz at tiers 1-2, 1209.6 MHz at tier 3.
    // - d1 (4x A715/A710): follows cpuKHz() (2707.2 / 2188.8 / 1670.4 / 1209.6 MHz).
    // - d2 (1x Cortex-X3): 2956.8 MHz at tier 0, 2476.8 MHz at tier 1 (smooths the 76 C cliff), shared below.
    unsigned cpuKHz(unsigned domain) const {
        const unsigned cap = cpuKHz();
        if (domain == 0u) {
            if (tier == 0u) return 1785600u;
            return cap > 1555200u ? 1555200u : cap;
        }
        if (domain == 2u) {
            if (tier == 0u) return 2956800u;
            if (tier == 1u) return 2476800u;
        }
        return cap;
    }
    unsigned gpuLevel(unsigned requested) const {
        // Cool tier 0 may use L7 (615 MHz), tier 1 L5 (475 MHz), tier 2 L3 (348 MHz),
        // and the hottest tier drops straight to L1 (220 MHz) as a hard thermal stop.
        const unsigned maxLevel = tier == 0u ? 7u : tier == 1u ? 5u : tier == 2u ? 3u : 1u;
        return requested < maxLevel ? requested : maxLevel;
    }
};
