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
        if (mc >= 85000 || (tier == 3 && mc >= 79000)) tier = 3;
        else if (mc >= 78000 || (tier >= 2 && mc >= 72000)) tier = 2;
        else if (mc >= 70000 || (tier >= 1 && mc >= 64000)) tier = 1;
        else tier = 0;
    }
    unsigned cpuKHz() const {
        return tier == 3 ? 960000u : tier == 2 ? 1200000u : tier == 1 ? 1440000u : 1728000u;
    }
    unsigned gpuLevel(unsigned requested) const {
        const unsigned maxLevel = 4u - tier;
        return requested < maxLevel ? requested : maxLevel;
    }
};
