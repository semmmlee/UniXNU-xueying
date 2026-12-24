// SPDX-License-Identifier: BSD-2-Clause-Patent
// Seed only the system login window. Leave explicit choices, user sessions,
// authentication, and unrelated accessibility options intact.
#include <CoreFoundation/CoreFoundation.h>

int main(void) {
    CFStringRef app = CFSTR("com.apple.loginwindow");
    CFStringRef key = CFSTR("accessibilitySettings");
    CFStringRef keyboard = CFSTR("virtualKeyboardOnOff");
    CFStringRef user = kCFPreferencesAnyUser, host = kCFPreferencesAnyHost;
    CFPropertyListRef old = CFPreferencesCopyValue(key, app, user, host);
    if (old && CFGetTypeID(old) != CFDictionaryGetTypeID()) {
        CFRelease(old);
        return 2;
    }
    if (old && CFDictionaryContainsKey((CFDictionaryRef)old, keyboard)) {
        CFRelease(old);
        return 0;
    }
    CFMutableDictionaryRef settings = old ?
        CFDictionaryCreateMutableCopy(NULL, 0, (CFDictionaryRef)old) :
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (old) CFRelease(old);
    if (!settings) return 3;
    CFDictionarySetValue(settings, keyboard, kCFBooleanTrue);
    CFPreferencesSetValue(key, settings, app, user, host);
    CFRelease(settings);
    return CFPreferencesSynchronize(app, user, host) ? 0 : 4;
}
