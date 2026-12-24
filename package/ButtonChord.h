// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Button transport bits 2 and 3 are volume. Bit 4 is internal to the
// generated HID adapter, never part of a consumer control report.
struct XueyingChord {
    bool held = false;
    unsigned apply(unsigned mask) {
        const unsigned volume = mask & 12u;
        if (!volume) held = false;
        if (held) return mask & ~12u;
        if (volume != 12u || (mask & 2u)) return mask;
        held = true;
        return 16u;
    }
};
