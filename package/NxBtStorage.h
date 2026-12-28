/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef NX_BT_STORAGE_H
#define NX_BT_STORAGE_H
#include "NxBtFirmware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One executor, one private read-only bluetooth_a mount per boot attempt.
 * Zero-initialize the structure and close only after the final firmware_put.
 * No wireless MAC addresses, NV partitions, or VFS paths are accessed. */
typedef struct {
    FatVolume *volume;
    NxBtSha256 hash;
    uint8_t *scratch;
    size_t capacity;
    void *mount;
} NxBtStorage;

int nx_bt_storage_open(NxBtStorage *out);
void nx_bt_storage_close(NxBtStorage *storage);

#ifdef __cplusplus
}
#endif
#endif
