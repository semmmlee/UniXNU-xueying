// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compile without an XNU SDK for the Linux preflight.
#define XUEYING_HOST_TEST
using boolean_t = int;
using cpu_id_t = void *;
using task_t = void *;
using IOReturn = int;
using ppnum_t = unsigned;
struct arm_saved_state_t;
class IOMemoryDescriptor;
constexpr int kIOReturnUnsupported = -1;
#include "../package/BootOptional.h"

static unsigned calls;
static int blocks[3];
extern "C" int native_ufs_store_read(uint64_t rel, uint32_t count, void *dst) {
    const unsigned i = calls++;
    return i < 3 && rel == 8 + i && count == 1 && dst == &blocks[i];
}

int main() {
    NativeUfsStoreRun runs[] = {{8, 1, blocks}, {9, 1, blocks+1}, {10, 1, blocks+2}};
    if (!native_ufs_store_readv(nullptr, 0) || native_ufs_store_readv(nullptr, 1) || calls) return 1;
    if (!native_ufs_store_readv(runs, 3) || calls != 3) return 2;
    calls = 0;
    runs[1].blocks = 0;
    if (native_ufs_store_readv(runs, 3) || calls != 2) return 3;
    if (native_gop_handoff_memory() ||
        native_gop_handoff_call(0, nullptr, nullptr, 0, nullptr, 0) != kIOReturnUnsupported) return 4;
    uint32_t n = 1;
    if (sheng_touch_trace_freeze(&n) || n || sheng_panel_power_control(1, 1) >= 0) return 5;
    return 0;
}
