// SPDX-License-Identifier: BSD-2-Clause-Patent
// Starts the OnePlus Open OLED backlight service (AppleARMBacklight.cpp) when backlight=1
// (or sheng-backlight=1 / sheng-backlight=2) is present in kernel boot args.
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_backlight_static_init(void) __asm__("__GLOBAL__sub_I_AppleARMBacklight.cpp");
extern "C" void open_backlight_start(void);
extern "C" {
volatile int32_t native_backlight_stats[16];
}

extern "C" void sheng_backlight_probe(void) {
    unsigned enabled = 0;
    const bool hasBacklight = PE_parse_boot_argn("backlight", &enabled, sizeof enabled) && enabled == 1u;
    const bool hasSheng = !hasBacklight && PE_parse_boot_argn("sheng-backlight", &enabled, sizeof enabled) &&
                          (enabled == 1u || enabled == 2u);
    if ((!hasBacklight && !hasSheng) || native_backlight_stats[0]) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        native_backlight_stats[9] = -12;
        native_backlight_stats[0] = -5;
        return;
    }
    native_backlight_static_init();
    const OSReturn status = OSMetaClass::postModLoad(handle);
    if (status) {
        native_backlight_stats[9] = status;
        native_backlight_stats[0] = -5;
        return;
    }
    open_backlight_start();
}
