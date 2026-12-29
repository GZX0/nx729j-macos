/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "NxBtFirmware.h"

/* Keep the private FatVolume layout on the C side of the host test. */
int nx_bt_host_read(FatRead read, uint64_t partition_bytes, const NxBtVersion *version,
                    NxBtPart part, uint16_t board, NxBtSha256 hash,
                    uint8_t *out, size_t capacity, size_t *verified) {
    FatVolume volume;
    *verified = 0;
    if (fat_mount(&volume, partition_bytes, read, NULL)) return NxBtReadError;
    return nx_bt_read(&volume, version, part, board, hash, out, capacity, verified);
}
int nx_bt_host_inventory(FatRead read, uint64_t partition_bytes, NxBtSha256 hash,
                         uint8_t *out, size_t capacity, unsigned *files) {
    FatVolume volume;
    *files = 0;
    if (fat_mount(&volume, partition_bytes, read, NULL)) return NxBtReadError;
    return nx_bt_inventory(&volume, hash, out, capacity, files);
}
