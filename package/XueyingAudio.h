// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace xueying_audio {
// SM8550 LPASS secondary TDM. Two consecutive 1 ms deinterleaved blocks.
// Input samples already have the chosen gain in signed Q31.
// Slot 0 = 0x34 Top-Left (+L), Slot 1 = 0x35 Bottom (+R), Slot 2 = 0x36 Top-Right (-L), Slot 3 = 0.
constexpr unsigned sampleRate = 48000, slots = 4, blockFrames = 48;
constexpr unsigned periodFrames = 2 * blockFrames;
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

struct DspState {
    int64_t hpPrevX[2];
    int64_t hpPrevY[2];
    int32_t lastOut[2];
    uint32_t fadeInRem;
};

/* C1-smooth fixed-point soft-knee limiter (bit-exact below -2.87 dBFS, ceiling -1.32 dBFS). */
inline int32_t softLimit(int64_t x) {
    constexpr int64_t kKnee = 0x5C000000LL;
    constexpr int64_t kHead = 0x12000000LL;
    constexpr int64_t kCeil = 0x6E000000LL;
    const int64_t ax = (x < 0) ? -x : x;
    if (ax <= kKnee) return static_cast<int32_t>(x);
    const int64_t d = ax - kKnee;
    int64_t y = kKnee + (kHead * d) / (kHead + d);
    if (y > kCeil) y = kCeil;
    return static_cast<int32_t>((x < 0) ? -y : y);
}

/* 1st-order ~82 Hz DC / sub-bass blocker (R = 1013/1024; protects micro-speaker excursion). */
inline int64_t dcBlock(DspState &st, int ch, int64_t x) {
    const int64_t y = (1013LL * (st.hpPrevY[ch] + x - st.hpPrevX[ch])) >> 10;
    st.hpPrevX[ch] = x;
    st.hpPrevY[ch] = y;
    return y;
}

/* Convert 96 interleaved S16LE stereo frames from ring into a 2 ms protected 4-slot TDM period. */
inline void processS16ToPeriod(DspState &st, Period &dst, const int16_t *ring,
                               uint32_t ringFrames, uint32_t startFrame, bool mute) {
    for (unsigned b = 0; b < 2; ++b) {
        for (unsigned f = 0; f < blockFrames; ++f) {
            int64_t sL = 0, sR = 0;
            if (!mute && ring && ringFrames) {
                const uint32_t idx = ((startFrame + b * blockFrames + f) % ringFrames) * 2u;
                sL = static_cast<int64_t>(ring[idx]) << 16;
                sR = static_cast<int64_t>(ring[idx + 1u]) << 16;
            }
            if (st.fadeInRem > 0u) {
                const uint32_t step = periodFrames - st.fadeInRem;
                sL = (sL * static_cast<int64_t>(step)) / static_cast<int64_t>(periodFrames);
                sR = (sR * static_cast<int64_t>(step)) / static_cast<int64_t>(periodFrames);
                --st.fadeInRem;
            }
            const int32_t limL = softLimit(dcBlock(st, 0, sL));
            const int32_t limR = softLimit(dcBlock(st, 1, sR));
            dst.samples[b][0][f] = limL;
            dst.samples[b][1][f] = limR;
            dst.samples[b][2][f] = (limL == INT32_MIN) ? INT32_MAX : -limL;
            dst.samples[b][3][f] = 0;
            st.lastOut[0] = limL;
            st.lastOut[1] = limR;
        }
    }
}

/* Click-free 2 ms linear ramp from lastOut to zero, resetting filter history. */
inline void fillFadeOutPeriod(DspState &st, Period &dst) {
    const int32_t startL = st.lastOut[0];
    const int32_t startR = st.lastOut[1];
    for (unsigned b = 0; b < 2; ++b) {
        for (unsigned f = 0; f < blockFrames; ++f) {
            const unsigned idx = b * blockFrames + f;
            const unsigned rem = (periodFrames > idx) ? (periodFrames - 1u - idx) : 0u;
            const int32_t fL = static_cast<int32_t>((static_cast<int64_t>(startL) * rem) / periodFrames);
            const int32_t fR = static_cast<int32_t>((static_cast<int64_t>(startR) * rem) / periodFrames);
            dst.samples[b][0][f] = fL;
            dst.samples[b][1][f] = fR;
            dst.samples[b][2][f] = (fL == INT32_MIN) ? INT32_MAX : -fL;
            dst.samples[b][3][f] = 0;
        }
    }
    st.hpPrevX[0] = st.hpPrevX[1] = 0;
    st.hpPrevY[0] = st.hpPrevY[1] = 0;
    st.lastOut[0] = st.lastOut[1] = 0;
}
}
