// SPDX-License-Identifier: BSD-2-Clause-Patent
// Simulate the board and ADSP probes calling into the same metaclass loader.
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

static unsigned adsp, battery, publish, attempts, inits, completed, starts, failure;
struct kmod_info_t { char name[8]; };
kmod_info_t g_kernel_kmod_info = {"nx729j"};
struct OSMetaClass {
    static void *preModLoad(const char *name) {
        assert(!strcmp(name, "nx729j"));
        ++attempts;
        return failure == 1 ? nullptr : &attempts;
    }
    static int postModLoad(void *handle) {
        assert(handle == &attempts && inits == 1);
        ++completed;
        return failure == 2;
    }
};
bool PE_parse_boot_argn(const char *key, unsigned *out, unsigned size) {
    assert(size == sizeof(*out));
    if (!strcmp(key, "adsp")) *out = adsp;
    else if (!strcmp(key, "battery")) *out = battery;
    else if (!strcmp(key, "nx-batt-ps")) *out = publish;
    else abort();
    return true;
}
#define NX729J_ADSP 1
#include "BatteryProbe.cpp"
extern "C" void native_battery_static_init() { ++inits; }
extern "C" void nx_power_source_start() { ++starts; }

int main(int argc, char **argv) {
    assert(argc == 2);
    failure = unsigned(atoi(argv[1]));
    for (adsp = 0; adsp <= 3; ++adsp)
        for (battery = 0; battery <= 2; ++battery)
            for (publish = 0; publish <= 2; ++publish) {
                if (adsp == 2 && battery == 2 && publish == 1) continue;
                sheng_battery_probe();
                nx_battery_channel_registered();
                assert(!attempts && !starts);
            }
    adsp = battery = 2;
    publish = 1;
    sheng_battery_probe();
    sheng_battery_probe();
    assert(attempts == 1 && inits == (failure != 1) && completed == inits && !starts);
    assert(native_battery_stats[0] == (failure == 1 ? -10 : failure == 2 ? -11 : 0));
    nx_battery_channel_registered();
    sheng_battery_probe();
    nx_battery_channel_registered();
    assert(starts == (failure == 0) && attempts == 1);
}
