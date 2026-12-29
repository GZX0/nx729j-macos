/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef NX_BT_FIRMWARE_H
#define NX_BT_FIRMWARE_H
#include "FatVolume.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Offline selection and validation only. No HCI commands, register or VFS access.
 * Use the 0xfc00 Command Complete return parameters, after the HCI opcode.
 * Capture the version before patching and the board reply after patching in
 * the same session. The reported patch version is not the target version. */
typedef struct {
    uint32_t product, soc;
    uint16_t rom, patch;
} NxBtVersion;
typedef enum { NxBtPatch = 1, NxBtNvm = 2 } NxBtPart;
typedef enum {
    NxBtOk, NxBtBadInput, NxBtBadReply, NxBtUnknownChip, NxBtUnknownBoard,
    NxBtReadError, NxBtBadSize, NxBtBadTlv, NxBtBadDigest
} NxBtResult;
typedef struct {
    char path[24]; /* relative to the local Bluetooth FAT partition */
    uint32_t bytes;
} NxBtFile;
/* SHA-256 of the exact input. Return zero on success. */
typedef int (*NxBtSha256)(const uint8_t *input, size_t bytes, uint8_t digest[32]);

NxBtResult nx_bt_version(const uint8_t *reply, size_t bytes, NxBtVersion *version);
NxBtResult nx_bt_board(const uint8_t *reply, size_t bytes, uint16_t *board);
/* Supply board=0 for the patch. NVM requires an exact board ID. */
NxBtResult nx_bt_select(const NxBtVersion *version, NxBtPart part, uint16_t board, NxBtFile *file);
/* Caller owns scratch. Only consume scratch[0..*verified) on success. The
 * mounted volume must be the device's Bluetooth partition. No .bin fallback. */
NxBtResult nx_bt_read(FatVolume *volume, const NxBtVersion *version, NxBtPart part,
                      uint16_t board, NxBtSha256 sha256, uint8_t *scratch,
                      size_t capacity, size_t *verified);
/* Verify the entire pinned A17 file set, never select a controller or BID.
 * On error, *files counts the entries verified before the first failure. */
NxBtResult nx_bt_inventory(FatVolume *volume, NxBtSha256 sha256, uint8_t *scratch,
                           size_t capacity, unsigned *files);

#ifdef __cplusplus
}
#endif
#endif
