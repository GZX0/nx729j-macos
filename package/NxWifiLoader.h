// SPDX-License-Identifier: BSD-2-Clause-Patent
// One PCI endpoint on the wireless worker. The ath12k shim keeps the file
// pointers for the whole boot. Never use the tablet's Data cache.
#pragma once
#include "NxWifiStorage.h"
#include <string.h>
namespace nx_wifi {
struct Blob { uint8_t *bytes; size_t size; };
struct Loader {
    Blob files[4];
    NxWifiCaps target;
    uint32_t pci, tcsr;
    bool matched, bound, ready;
    // MHI needs AMSS before WLFW can reply to a capabilities request.
    bool identify(uint32_t id, uint32_t version) {
        NxWifiFile file{};
        ready = matched = false;
        if ((pci && (pci != id || tcsr != version)) ||
            nx_wifi_select(id, version, nullptr, NxWifiAmss, &file) != NxWifiOk) return false;
        pci = id;
        tcsr = version;
        matched = true;
        return true;
    }
    void beginRequest() { ready = false; }
    bool accept(const NxWifiCaps &caps) {
        NxWifiFile file{};
        ready = false;
        if (!matched || !files[0].bytes ||
            nx_wifi_select(pci, tcsr, &caps, NxWifiBdf, &file) != NxWifiOk) return false;
        // A second attachment cannot inherit a different target's cache.
        if (bound && (target.chip != caps.chip || target.family != caps.family ||
                      target.soc != caps.soc || target.board != caps.board)) return false;
        target = caps;
        bound = ready = true;
        return true;
    }
    int get(const char *name, const uint8_t **out, size_t *size) {
        if (!out || !size) return -1;
        *out = nullptr;
        *size = 0;
        if (!matched || !name) return -1;
        NxWifiPart part;
        if (!strcmp(name, "amss.bin")) part = NxWifiAmss;
        else if (!ready) return -1;
        else if (!strcmp(name, "regdb.bin")) part = NxWifiRegdb;
        else if (!strcmp(name, "board.bin")) part = NxWifiBdf;
        else if (!strcmp(name, "m3.bin")) part = NxWifiPhy;
        else return -1; // includes board-2.bin, join.txt and generic fallbacks
        Blob &file = files[unsigned(part) - 1];
        if (!file.bytes) {
            Blob temp{};
            // Preserve the storage errno for the AMSS readiness wait.
            const int rc = nx_wifi_storage_read(pci, tcsr, part == NxWifiAmss ? nullptr : &target,
                                                part, &temp.bytes, &temp.size);
            if (rc) return -rc;
            file = temp;
        }
        *out = file.bytes;
        *size = file.size;
        return 0;
    }
};
} // namespace nx_wifi
