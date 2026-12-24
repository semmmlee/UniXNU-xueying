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
        return tier == 3 ? 1210000u : tier == 2 ? 1670000u : tier == 1 ? 2054000u : 2496000u;
    }
    // d0 is the 3x Cortex-A510 cluster. Keep it at 1555 MHz so the shared
    // power budget stays available to d1 (A715/A710) and d2 (Cortex-X3).
    unsigned cpuKHz(unsigned domain) const {
        const unsigned cap = cpuKHz();
        return domain == 0u && cap > 1555000u ? 1555000u : cap;
    }
    unsigned gpuLevel(unsigned requested) const {
        // The hottest tier goes straight to L1 as a hard thermal stop; the
        // normal tiers move from L4/L3/L2 up to L5/L4/L3.
        const unsigned maxLevel = tier == 3u ? 1u : 5u - tier;
        return requested < maxLevel ? requested : maxLevel;
    }
};
