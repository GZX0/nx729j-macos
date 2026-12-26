/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "NxWifiFirmware.h"

/* Keep the FatVolume layout on the C side of the test. */
int nx_wifi_host_read(FatRead read, uint64_t bytes, uint32_t pci, uint32_t tcsr,
                      const NxWifiCaps *caps, NxWifiPart part, NxWifiSha256 hash,
                      uint8_t *out, size_t capacity, size_t *verified) {
    FatVolume volume;
    *verified = 0;
    if (fat_mount(&volume, bytes, read, NULL)) return NxWifiReadError;
    return nx_wifi_read(&volume, pci, tcsr, caps, part, hash, out, capacity, verified);
}
