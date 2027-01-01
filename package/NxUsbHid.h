// SPDX-License-Identifier: BSD-2-Clause-Patent
// Called by the single, ordered USB host worker only. The worker has set
// the HID protocol, owns the live slot and checked the transfer completion.
// Discard completions from retired xHC slots before calling this bridge.
#pragma once
#include <stdint.h>

class IOService;
extern "C" void nx_usb_hid_ready(IOService *resource);
extern "C" bool nx_usb_hid_attach(uint64_t generation, unsigned port, unsigned protocol);
extern "C" bool nx_usb_hid_report(uint64_t generation, unsigned port, unsigned protocol,
                                  const uint8_t *data, unsigned length);
extern "C" void nx_usb_hid_detach(uint64_t generation, unsigned port, unsigned protocol);
extern "C" void nx_usb_hid_revoke(uint64_t generation);

namespace nx_usb_hid {
enum : unsigned { Keyboard = 1, Mouse = 2, Wheel = 4, LastPort = 31 };

// No IOService, report memory or DMA address crosses the worker boundary.
// Revoke all children before releasing the hub session, also on errors.
struct Sink {
    bool attach(uint64_t generation, unsigned port, unsigned protocol) {
        return nx_usb_hid_attach(generation,port,protocol);
    }
    bool report(uint64_t generation, unsigned port, unsigned protocol,
                const uint8_t *data, unsigned length) {
        return nx_usb_hid_report(generation,port,protocol,data,length);
    }
    void detach(uint64_t generation, unsigned port, unsigned protocol) {
        nx_usb_hid_detach(generation,port,protocol);
    }
    void revoke(uint64_t generation) { nx_usb_hid_revoke(generation); }
};
} // namespace nx_usb_hid
