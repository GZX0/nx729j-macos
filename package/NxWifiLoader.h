// SPDX-License-Identifier: BSD-2-Clause-Patent
// One PCI endpoint on the wireless worker. The ath12k shim keeps the file
// pointers for the whole boot. A boot selects one complete firmware set.
#pragma once
#include "NxWifiStorage.h"
#include <string.h>
namespace nx_wifi {
struct Blob { uint8_t *bytes; size_t size; };
struct Loader {
    Blob files[4];
    NxWifiCaps target;
    uint32_t pci, tcsr, subsystem;
    bool matched, bound, ready, linuxFw;
    // MHI needs AMSS before WLFW can reply to a capabilities request.
    bool identify(uint32_t id, uint32_t version, uint32_t sub = 0, bool useLinux = false) {
        NxWifiFile file{};
        ready = matched = false;
        if ((pci && (pci != id || tcsr != version || subsystem != sub || linuxFw != useLinux)) ||
            (useLinux && sub != 0x110717cb) ||
            nx_wifi_select(id, version, nullptr, NxWifiAmss, &file) != NxWifiOk) return false;
        pci = id;
        tcsr = version;
        subsystem = sub;
        linuxFw = useLinux;
        matched = true;
        return true;
    }
    void beginRequest() { ready = false; }
    bool accept(const NxWifiCaps &caps) {
        NxWifiFile file{};
        ready = false;
        // The separately installed board.bin is the original linux-firmware
        // chip=2, board=255 element. The addon's board-2 has *modified* BDFs.
        if (!matched || !files[0].bytes || (linuxFw && caps.board != 0xff) ||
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
            const int rc = linuxFw ? nx_wifi_linux_read(name, &temp.bytes, &temp.size) :
                nx_wifi_storage_read(pci, tcsr, part == NxWifiAmss ? nullptr : &target,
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
