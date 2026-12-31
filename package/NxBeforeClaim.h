// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private to board code. Synchronous readers run under the same lease as
// IPCC/ADSP admission. The caller never supplies a function or address from
// a sysctl request. Do not route an asynchronous task or a writer here.
#pragma once
namespace nx_before_claim {
using Ready = bool (*)();
using Reader = int (*)(char *, unsigned, Ready);
#if defined(KERNEL)
extern "C" int nx_adsp_before_claim(char *, unsigned, Reader) __attribute__((weak_import));
#elif defined(NX_BEFORE_CLAIM_TEST)
extern "C" int nx_adsp_before_claim(char *, unsigned, Reader);
#endif
inline int run(char *text, unsigned capacity, Reader reader) {
    if (!text || capacity < 2 || !reader) return -EINVAL;
    text[0] = 0;
#if defined(KERNEL) || defined(NX_BEFORE_CLAIM_TEST)
    // Preliminary selection only. The owner rechecks the entire boot profile
    // and lifecycle under its lease even if all these literals match.
    char dsp[3]={}, co[3]={}, audio[3]={}, panel[3]={};
    if (!PE_parse_boot_arg_str("adsp",dsp,sizeof dsp) || dsp[0]!='2' || dsp[1] ||
        !PE_parse_boot_arg_str("nx-co",co,sizeof co) || co[0]!='1' || co[1] ||
        !PE_parse_boot_arg_str("audio",audio,sizeof audio) || audio[0]!='0' || audio[1] ||
        !PE_parse_boot_arg_str("nx-panel",panel,sizeof panel) || panel[0]!='4' || panel[1]) return -ENOTSUP;
#ifdef KERNEL
    if (!nx_adsp_before_claim) return -ENOTSUP;
#endif
    return nx_adsp_before_claim(text,capacity,reader);
#else
    return -ENOTSUP;
#endif
}

// Only passive TLMM and GCC observations can cross the claim boundary.
// SPMI, IRQ, rail and other readers must continue to use run() above.
#if defined(KERNEL)
extern "C" int nx_adsp_observe_pads(char *, unsigned, Reader) __attribute__((weak_import));
#elif defined(NX_RUNTIME_PADS_TEST)
extern "C" int nx_adsp_observe_pads(char *, unsigned, Reader);
#endif
inline int runPads(char *text, unsigned capacity, Reader reader) {
    const int rc=run(text,capacity,reader);
#if defined(KERNEL) || defined(NX_RUNTIME_PADS_TEST)
    if (rc!=-EBUSY) return rc;
#ifdef KERNEL
    if (!nx_adsp_observe_pads) return rc;
#endif
    return nx_adsp_observe_pads(text,capacity,reader);
#else
    return rc;
#endif
}
} // namespace nx_before_claim
