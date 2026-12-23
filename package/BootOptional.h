// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// Included once by SourceStorage.cpp in the force-loaded storage archive.
// Static XNU cannot leave weak imports unresolved. As in UniXNU's BootLogDefaults,
// a linked driver's strong definition takes precedence over each fallback.
#include <stdint.h>
#include <stddef.h>
#ifndef XUEYING_HOST_TEST
#include <machine/machine_routines.h>
#include <arm/thread.h>
#include <IOKit/IOMemoryDescriptor.h>
#endif

#define XUEYING_OPTIONAL __attribute__((weak, visibility("hidden")))
extern "C" {
XUEYING_OPTIONAL volatile uint32_t sheng_system_sleeping = 0;
XUEYING_OPTIONAL volatile uint32_t native_legacy_panel_off = 0;
XUEYING_OPTIONAL volatile uint32_t native_external_display_active = 0;
XUEYING_OPTIONAL bool sheng_sched_has_active_gpu_render(void) { return false; }
XUEYING_OPTIONAL void sheng_sched_note_gpu_client_thread(void) {}
XUEYING_OPTIONAL void sheng_wait_display_ready(uint32_t) {}

// Only the corresponding XNU patches invoke these callbacks.
XUEYING_OPTIONAL void (*arm64_platform_sleep_hook)(boolean_t) = nullptr;
XUEYING_OPTIONAL boolean_t (*arm64_platform_idle_enter_hook)(cpu_id_t, boolean_t, boolean_t (*)(void)) = nullptr;
XUEYING_OPTIONAL void (*arm64_platform_idle_resume_hook)(cpu_id_t) = nullptr;
XUEYING_OPTIONAL bool (*sheng_pmu_fixup)(arm_saved_state_t *) = nullptr;
XUEYING_OPTIONAL void (*sheng_user_fault_hook)(int, const int64_t *, unsigned) = nullptr;
XUEYING_OPTIONAL void (*sheng_unnest_hook)(uint64_t, uint64_t) = nullptr;
XUEYING_OPTIONAL void (*sheng_user_exit_hook)(int, int, uint32_t, uint64_t, const char *, const char *) = nullptr;
XUEYING_OPTIONAL uint64_t sheng_sb_wait_tid = 0;
XUEYING_OPTIONAL void (*sheng_sb_wait_hook)(unsigned, uint64_t, unsigned, int, uint32_t) = nullptr;

XUEYING_OPTIONAL int sheng_panel_power_control(int, int) { return -1; }
XUEYING_OPTIONAL int sheng_panel_power_stats(uint32_t [8]) { return 0; }
XUEYING_OPTIONAL int sheng_display_standby_diag_row(unsigned, char *, size_t) { return 0; }
struct touch_trace_row;
XUEYING_OPTIONAL const struct touch_trace_row *sheng_touch_trace_freeze(uint32_t *count) {
    if (count) *count = 0;
    return nullptr;
}
struct cpufreq_rec;
XUEYING_OPTIONAL struct cpufreq_rec *native_cpufreq_ring = nullptr;
XUEYING_OPTIONAL volatile uint64_t (*native_legacy_ring)[2] = nullptr;

// No GOP presenter or pmap diagnostics in the initial framebuffer configuration.
XUEYING_OPTIONAL IOReturn native_gop_handoff_call(uint32_t, task_t, const void *, size_t, void *, size_t) {
    return kIOReturnUnsupported;
}
XUEYING_OPTIONAL IOMemoryDescriptor *native_gop_handoff_memory(void) { return nullptr; }
XUEYING_OPTIONAL unsigned native_pmap_user_mappings(ppnum_t, void **, uint64_t *, char *) { return 0; }

// Match NativeRamBlock's single-run fallback, including immediate failure propagation.
// The real NativeUfs entry point validates each request against the store window.
struct NativeUfsStoreRun { uint64_t rel; uint32_t blocks; void *dst; };
int native_ufs_store_read(uint64_t, uint32_t, void *);
XUEYING_OPTIONAL int native_ufs_store_readv(const NativeUfsStoreRun *runs, uint32_t count) {
    if (count && !runs) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!native_ufs_store_read(runs[i].rel, runs[i].blocks, runs[i].dst)) return 0;
    }
    return 1;
}
}
#undef XUEYING_OPTIONAL
