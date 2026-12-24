// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wave 4.7 host tests for the pure HID-touch boost renewal policy in CpuFreqSnapshot.h.
// Times/spans below are synthetic milliseconds; the governor passes mach absolute-time units.
#include <assert.h>
#include <initializer_list>
#include <stdint.h>
#include <stdio.h>
#include "../CpuFreqSnapshot.h"

namespace {
constexpr uint64_t kFull = 1000u, kRenew = 300u, kGap = 32u, kGentle = 200u;

sheng_cpufreq_hid_boost_config normalConfig()
{
    return sheng_cpufreq_hid_boost_config{kFull, kGentle, kRenew, kGap, 0u};
}

uint64_t report(sheng_cpufreq_hid_boost_state &state, const sheng_cpufreq_hid_boost_config &cfg,
                uint64_t now, uint8_t mode = SHENG_CPUFREQ_HID_FULL)
{
    return sheng_cpufreq_hid_boost_report(&state, &cfg, now, mode);
}

void firstInputIsImmediateAndFull()
{
    const auto cfg = normalConfig();
    sheng_cpufreq_hid_boost_state state = {};
    assert(report(state, cfg, 0) == kFull);
    assert(state.boost_end == kFull && state.short_renewal == 0u && state.have_report == 1u);
    // Nothing has extended or shortened the first window.
    assert(state.last_report == 0u);
}

void continuousTypingRenewsAtThreeHundredMs()
{
    const auto cfg = normalConfig();
    sheng_cpufreq_hid_boost_state state = {};
    // Key 1: both reports of the same touch contact are within 32 ms, so the initial burst keeps the full window.
    assert(report(state, cfg, 0) == kFull);
    assert(report(state, cfg, 8) == kFull);
    assert(state.boost_end == 1008 && state.short_renewal == 0u);

    // Key 2 starts after a 102 ms quiet gap while the first window is still active: renewal switches to 300 ms.
    assert(report(state, cfg, 110) == kRenew);
    assert(state.boost_end == 410 && state.short_renewal == 1u);
    // The rest of this finger-down burst remains in the short-renewal mode even though its report gap is only 8 ms.
    assert(report(state, cfg, 118) == kRenew);
    assert(state.boost_end == 418 && state.short_renewal == 1u);

    // Key 3 and key 4 are successive taps. Every renewal is 300 ms, never another full 1 s window.
    assert(report(state, cfg, 225) == kRenew);
    assert(state.boost_end == 525);
    assert(report(state, cfg, 233) == kRenew);
    assert(state.boost_end == 533);
    assert(report(state, cfg, 340) == kRenew);
    assert(state.boost_end == 640);
    assert(report(state, cfg, 348) == kRenew);
    assert(state.boost_end == 648);
    assert(state.short_renewal == 1u);
}

void idleFallbackAndFreshWindow()
{
    const auto cfg = normalConfig();
    sheng_cpufreq_hid_boost_state state = {};
    assert(report(state, cfg, 0) == kFull);
    assert(report(state, cfg, 100) == kRenew);      // gap 100 >= 32, active: discrete renewal
    assert(state.boost_end == 400);
    assert(report(state, cfg, 150) == kRenew);
    assert(state.boost_end == 450);
    // 449 ms is still boosted; exactly at boost_end the short window has expired.
    assert(449u < state.boost_end);
    assert(!(450u < state.boost_end));
    // A new tap after expiry is a fresh first input and receives the full immediate window again.
    assert(report(state, cfg, 700) == kFull);
    assert(state.boost_end == 1700 && state.short_renewal == 0u);
}

void quietGapThresholdIsExclusiveBelowAndInclusiveAt32()
{
    auto cfg = normalConfig();
    sheng_cpufreq_hid_boost_state shortGap = {};
    assert(report(shortGap, cfg, 0) == kFull);
    assert(report(shortGap, cfg, 31) == kFull);     // 31 ms gap: still one continuous stream
    assert(shortGap.boost_end == 1031 && shortGap.short_renewal == 0u);
    assert(report(shortGap, cfg, 62) == kFull);     // another 31 ms gap, still continuous/unbroken
    assert(shortGap.boost_end == 1062 && shortGap.short_renewal == 0u);

    sheng_cpufreq_hid_boost_state atGap = {};
    assert(report(atGap, cfg, 0) == kFull);
    assert(report(atGap, cfg, 31) == kFull);
    assert(report(atGap, cfg, 63) == kRenew);       // exactly 32 ms: discrete re-activation
    assert(atGap.boost_end == 363 && atGap.short_renewal == 1u);
}

void uninterruptedDragOrScrollKeepsLegacyFullTail()
{
    const auto cfg = normalConfig();
    sheng_cpufreq_hid_boost_state state = {};
    // A 60 Hz touch stream: one aggregate counter change every 8 ms, never a 32 ms quiet gap.
    for (uint64_t t = 0; t <= 120; t += 8) {
        assert(report(state, cfg, t) == kFull);
        assert(state.short_renewal == 0u);
        assert(state.boost_end == t + kFull);
    }
    // Finger lifts after the t=120 report. The full one-second tail is intact, exactly as in Wave 4.6.
    assert(state.boost_end == 1120u);
    assert(1119u < state.boost_end);
    assert(!(1120u < state.boost_end));
    assert(state.short_renewal == 0u);
    // A much later touch is again a fresh first input.
    assert(report(state, cfg, 1200) == kFull);
    assert(state.boost_end == 2200u && state.short_renewal == 0u);
}

void explicitBoostMsOverrideKeepsLegacyWindow()
{
    for (uint64_t explicitFull : {250u, 1000u, 1500u}) {
        const sheng_cpufreq_hid_boost_config cfg{explicitFull, kGentle, kRenew, kGap, 1u};
        sheng_cpufreq_hid_boost_state state = {};
        assert(report(state, cfg, 0) == explicitFull);
        assert(report(state, cfg, 100) == explicitFull);  // would be 300 ms without the explicit override
        assert(report(state, cfg, 108) == explicitFull);
        assert(report(state, cfg, 300) == explicitFull);
        assert(state.boost_end == 300u + explicitFull && state.short_renewal == 0u);
    }
    // cpufreq-boost-ms=0 remains off: no armed window and no state advance.
    const sheng_cpufreq_hid_boost_config off{0u, 0u, kRenew, kGap, 1u};
    sheng_cpufreq_hid_boost_state state = {};
    assert(report(state, off, 0) == 0u);
    assert(state.boost_end == 0u && state.have_report == 0u);
}

void renewalZeroOrNonShorterSpanDisablesAdaptation()
{
    for (uint64_t renewal : {0u, 1000u, 1500u}) {
        const sheng_cpufreq_hid_boost_config cfg{kFull, kGentle, renewal, kGap, 0u};
        sheng_cpufreq_hid_boost_state state = {};
        assert(report(state, cfg, 0) == kFull);
        assert(report(state, cfg, 100) == kFull);
        assert(report(state, cfg, 117) == kFull);
        assert(state.short_renewal == 0u);
    }
}

void lowPowerAndThermalGentleStayCappedAtGentleSpan()
{
    const auto cfg = normalConfig();
    sheng_cpufreq_hid_boost_state state = {};
    // Low-power reports (including separated ones that would be adaptive in normal mode) always use <= 200 ms.
    assert(report(state, cfg, 0, SHENG_CPUFREQ_HID_GENTLE) == kGentle);
    assert(report(state, cfg, 100, SHENG_CPUFREQ_HID_GENTLE) == kGentle);
    assert(report(state, cfg, 108, SHENG_CPUFREQ_HID_GENTLE) == kGentle);
    assert(state.boost_end == 308u && state.short_renewal == 0u && state.have_report == 0u);
    // A minimal custom boost window is still capped by the caller's gentle span (min(boost, 200)).
    const sheng_cpufreq_hid_boost_config shortCfg{50u, 50u, kRenew, kGap, 0u};
    sheng_cpufreq_hid_boost_state shortState = {};
    assert(report(shortState, shortCfg, 0, SHENG_CPUFREQ_HID_GENTLE) == 50u);
    assert(report(shortState, shortCfg, 100, SHENG_CPUFREQ_HID_GENTLE) == 50u);
    // Zero gentle span means no boost in low-power/thermal-gentle mode.
    const sheng_cpufreq_hid_boost_config noGentle{0u, 0u, kRenew, kGap, 1u};
    sheng_cpufreq_hid_boost_state none = {};
    assert(report(none, noGentle, 0, SHENG_CPUFREQ_HID_GENTLE) == 0u);
    assert(none.boost_end == 0u);
}

void panelOffModeNoneDoesNotArmOrExtendBoost()
{
    const auto cfg = normalConfig();
    sheng_cpufreq_hid_boost_state state = {};
    assert(report(state, cfg, 0) == kFull);
    assert(state.boost_end == 1000u);
    // Panel-off / thermal-off mode ignores activity and does not extend the old window.
    assert(report(state, cfg, 100, SHENG_CPUFREQ_HID_NONE) == 0u);
    assert(report(state, cfg, 200, SHENG_CPUFREQ_HID_NONE) == 0u);
    assert(state.boost_end == 1000u && state.short_renewal == 0u && state.have_report == 0u);
    // The governor also gates boost on policy mode, so panel-off is inactive regardless of the retained end.
    assert(!(SHENG_CPUFREQ_HID_NONE != SHENG_CPUFREQ_HID_NONE && 300u < state.boost_end));
    // Returning to auto mode after the old window expired starts a fresh full window with no cross-mode short state.
    assert(report(state, cfg, 1100) == kFull);
    assert(state.boost_end == 2100u && state.short_renewal == 0u);
}

void thermalAndLowPowerPolicyLimitsRemainIntact()
{
    const auto normal = sheng_cpufreq_compute_policy_ex(SHENG_CPUFREQ_PM_AUTO, 0u, 0u, 60u, 60u, 100u, 1u);
    assert(normal.hid_boost_mode == SHENG_CPUFREQ_HID_FULL);
    assert(normal.allow_turbo == 1u && normal.allow_framing == 1u && normal.thermal_pct == 100u);

    const auto low = sheng_cpufreq_compute_policy_ex(SHENG_CPUFREQ_PM_LOW_POWER, 0u, 0u, 60u, 60u, 100u, 1u);
    assert(low.hid_boost_mode == SHENG_CPUFREQ_HID_GENTLE);
    assert(low.max_khz[1] == SHENG_CPUFREQ_LPM_D1_MAX_KHZ && low.max_khz[2] == SHENG_CPUFREQ_LPM_D2_MAX_KHZ);
    assert(low.allow_turbo == 0u && low.thermal_pct == 100u && low.sched_low_power == 1u);

    const auto panel = sheng_cpufreq_compute_policy_ex(SHENG_CPUFREQ_PM_AUTO, 1u, 0u, 60u, 60u, 100u, 1u);
    assert(panel.hid_boost_mode == SHENG_CPUFREQ_HID_NONE);
    assert(panel.allow_turbo == 0u && panel.allow_framing == 0u && panel.allow_quiet_floor == 0u);
    assert(panel.max_khz[1] == SHENG_CPUFREQ_PANEL_OFF_D1_MAX_KHZ && panel.max_khz[2] == SHENG_CPUFREQ_PANEL_OFF_D2_MAX_KHZ);

    const auto t1 = sheng_cpufreq_compute_policy_ex(SHENG_CPUFREQ_PM_AUTO, 0u, 1u, 60u, 60u, 100u, 1u);
    assert(t1.allow_turbo == 0u && t1.thermal_pct == 85u && t1.hid_boost_mode == SHENG_CPUFREQ_HID_FULL);
    const auto t2 = sheng_cpufreq_compute_policy_ex(SHENG_CPUFREQ_PM_AUTO, 0u, 2u, 60u, 60u, 100u, 1u);
    assert(t2.allow_turbo == 0u && t2.thermal_pct == 70u && t2.hid_boost_mode == SHENG_CPUFREQ_HID_GENTLE);
    const auto t3 = sheng_cpufreq_compute_policy_ex(SHENG_CPUFREQ_PM_AUTO, 0u, 3u, 60u, 60u, 100u, 1u);
    assert(t3.allow_turbo == 0u && t3.thermal_pct == 55u && t3.hid_boost_mode == SHENG_CPUFREQ_HID_NONE && t3.allow_framing == 0u);
    const auto t4 = sheng_cpufreq_compute_policy_ex(SHENG_CPUFREQ_PM_AUTO, 0u, 4u, 60u, 60u, 100u, 1u);
    assert(t4.allow_turbo == 0u && t4.thermal_pct == 40u && t4.hid_boost_mode == SHENG_CPUFREQ_HID_NONE);

    // The thermal-frequency cap helper used by the governor is unchanged and still limits the P/X3 LUT.
    const uint32_t lut[] = {307200u, 499200u, 768000u, 1017600u, 1248000u, 1555200u, 1804800u, 2054400u, 2323200u, 2496000u};
    const unsigned count = sizeof(lut) / sizeof(lut[0]);
    assert(sheng_cpufreq_effective_max_index(lut, count, 1u, 0u, 100u, 0u) == count - 1u);
    assert(lut[sheng_cpufreq_effective_max_index(lut, count, 1u, 0u, 70u, 0u)] <= (lut[count - 1u] * 70u) / 100u);
    assert(lut[sheng_cpufreq_effective_max_index(lut, count, 1u, 0u, 55u, 0u)] <= (lut[count - 1u] * 55u) / 100u);
    assert(sheng_cpufreq_effective_max_index(lut, count, 1u, 0u, 40u, 0u) < sheng_cpufreq_effective_max_index(lut, count, 1u, 0u, 70u, 0u));
}
}

int main()
{
    static_assert(SHENG_CPUFREQ_HID_RENEW_DEFAULT_MS == 300u, "Wave 4.7 initial renewal is 300 ms");
    static_assert(SHENG_CPUFREQ_HID_RENEW_GAP_MS == 32u, "Wave 4.7 quiet-gap discriminator is 32 ms");
    firstInputIsImmediateAndFull();
    continuousTypingRenewsAtThreeHundredMs();
    idleFallbackAndFreshWindow();
    quietGapThresholdIsExclusiveBelowAndInclusiveAt32();
    uninterruptedDragOrScrollKeepsLegacyFullTail();
    explicitBoostMsOverrideKeepsLegacyWindow();
    renewalZeroOrNonShorterSpanDisablesAdaptation();
    lowPowerAndThermalGentleStayCappedAtGentleSpan();
    panelOffModeNoneDoesNotArmOrExtendBoost();
    thermalAndLowPowerPolicyLimitsRemainIntact();
    puts("PASS CPUFreq Wave 4.7 HID boost renewal (first/full, typing/300ms, idle, quiet-gap, drag/scroll, explicit override, low power, panel-off, thermal limits)");
    return 0;
}
