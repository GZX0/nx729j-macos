// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Only the manually selected R5/PMIC profile may defer ADSP startup until
// after the radio has finished its power requests. Both drivers check it.
namespace nx_online {
inline bool selected() {
    unsigned value = 0;
    return PE_parse_boot_argn("nx-co", &value, sizeof value) && value != 0;
}
// Menu and built-in arguments in this profile are single decimal digits.
// A parsed 32-bit value alone can alias a longer or suffixed argument.
inline bool digit(const char *name, unsigned value) {
    char literal[3] = {};
    return value < 10 && PE_parse_boot_arg_str(name, literal, sizeof literal) &&
           literal[0] == char('0' + value) && !literal[1];
}
inline bool allowed() {
    struct Arg { const char *name; unsigned required; };
    constexpr Arg exact[] = {
        {"nx-co",1}, {"adsp",2}, {"battery",2}, {"als",0}, {"audio",0},
        {"wifi",5}, {"nx-dma",1}, {"nx-wcn-power",1}, {"ethernet",1},
        {"native-ufs-root",1}, {"native-ufs-coherent",0}, {"data-persist",2},
        {"nx-touch",2}, {"buttons",2}, {"gpu-addon",1},
        {"usb",0}, {"cam",0}, {"cpufreq",0}, {"cpufreq-boost",0}, {"thermal",0},
        {"thermal-level",0}, {"board-clock",0}, {"platform-sleep",0},
        {"dpu-scanout",0}, {"memory-outside",0}, {"sheng-video",0},
        {"log",1}, {"log-audio",1},
    };
    unsigned v = 0;
    // Both landscape modes keep the same GOP mapping and DMA exclusions.
    if (!PE_parse_boot_argn("nx-panel", &v, sizeof v) || (v != 3 && v != 4) ||
        !digit("nx-panel",v)) return false;
    for (const auto &arg : exact)
        if (!PE_parse_boot_argn(arg.name, &v, sizeof v) || v != arg.required ||
            !digit(arg.name,v)) return false;
    // XNU falls back to BootWatchdogPolicy.c's built-in gpu-pool=0.
    // Require the literal disabled value. A 32-bit numeric lookup can
    // truncate a larger value to zero. Keep the versioned key in the image
    // so the packer can distinguish kernels that reject their own default.
    static constexpr char policy[] __attribute__((used)) = "nx-online-v2:gpu-pool";
    if (!digit(policy + sizeof("nx-online-v2:") - 1,0)) return false;
    // No publisher, alternate firmware, installer or other RSC clients.
    constexpr const char *absent[] = {
        "nx-batt-ps", "adsp-fw", "nx-lfw", "nx-kiwi", "nx-rails", "nx-acm", "nx-acm-preflight",
        "bluetooth", "nx-rsc-owner", "fingerprint", "keyboard", "backlight",
        "dp", "data-reset", "autoreset", "native-ufs-probe"
    };
    for (const char *key : absent)
        if (PE_parse_boot_argn(key, &v, sizeof v)) return false;
    return true;
}
} // namespace nx_online
