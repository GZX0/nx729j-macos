// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single trial request accepted by the C sysctl and the C++ worker bridge.
// 1..6 remain standalone manual requests. A script may also pin a trial to
// the exact discovery round (1..16) and its observed attempted bitmap.
#pragma once
static inline unsigned nx_trial_kind(unsigned value) { return value&7u; }
static inline unsigned nx_trial_tried(unsigned value) { return (value>>3)&63u; }
static inline unsigned nx_trial_round(unsigned value) { return value>>9; }
static inline int nx_trial_request_valid(unsigned value) {
    const unsigned kind=nx_trial_kind(value);
    const unsigned round=nx_trial_round(value);
    return kind>=1 && kind<=6 && round<=16 && (round || value==kind) &&
           !(nx_trial_tried(value)&(1u<<(kind-1)));
}
