// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace xueying_audio {
// SM8550 LPASS secondary TDM. Two consecutive 1 ms deinterleaved blocks.
// Input samples already have the chosen gain in signed Q31. No DSP or
// amplifier writes here. Keep muted until a calibrated playback path exists.
constexpr unsigned sampleRate = 48000, slots = 4, blockFrames = 48;
constexpr unsigned bitClock = sampleRate * slots * 32;
struct Period { int32_t samples[2][slots][blockFrames]; };
static_assert(sizeof(Period) == 1536 && bitClock == 6144000, "Secondary TDM format");
inline void pack(Period &dst, const int32_t *stereo, bool mute) {
    for (unsigned b = 0; b < 2; ++b) {
        for (unsigned f = 0; f < blockFrames; ++f) {
            const unsigned i = 2 * (b * blockFrames + f);
            const int32_t left = (mute || !stereo) ? 0 : stereo[i];
            dst.samples[b][0][f] = left;
            dst.samples[b][1][f] = (mute || !stereo) ? 0 : stereo[i+1];
            dst.samples[b][2][f] = (left == INT32_MIN) ? INT32_MAX : -left;
            dst.samples[b][3][f] = 0;
        }
    }
}
}
