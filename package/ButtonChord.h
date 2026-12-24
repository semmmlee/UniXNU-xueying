// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Button bits 2 and 3 are volume. The high nibble selects one phase
// of the accessibility chord, consumed only by the macOS HID adapter.
struct OpenShortcut {
    unsigned char mods, key;
    static OpenShortcut report(unsigned phase) {
        return {static_cast<unsigned char>(phase < 4 && phase ? 0x0c : 0),
                static_cast<unsigned char>(phase == 2 ? 0x3e : 0)};
    }
};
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
