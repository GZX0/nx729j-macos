/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef NX_WIFI_FIRMWARE_H
#define NX_WIFI_FIRMWARE_H
#include "FatVolume.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Kiwi mission-mode files. All identifiers are observations supplied
 * by the caller. This code never accesses PCIe, starts MHI or sends QMI. */
typedef struct {
    uint32_t chip, family, board, soc;
} NxWifiCaps;
typedef enum { NxWifiAmss = 1, NxWifiRegdb, NxWifiBdf, NxWifiPhy } NxWifiPart;
typedef enum {
    NxWifiOk, NxWifiBadInput, NxWifiBadReply, NxWifiUnknownChip, NxWifiUnknownBoard,
    NxWifiReadError, NxWifiBadSize, NxWifiBadElf, NxWifiBadDigest
} NxWifiResult;
typedef struct {
    char path[32]; /* relative to the local modem FAT partition */
    uint32_t bytes;
} NxWifiFile;
typedef int (*NxWifiSha256)(const uint8_t *input, size_t bytes, uint8_t digest[32]);
#define NX_WIFI_AMSS_BYTES 6008896u
/* This read can precede enumeration. It identifies a file only. The caller
 * must validate the actual PCI ID and revision before releasing it to MHI. */
NxWifiResult nx_wifi_read_candidate(FatVolume *volume, NxWifiSha256 sha256,
                                    uint8_t *scratch, size_t capacity, size_t *verified);

/* Caller verifies QRTR peer, service and session. Pass the complete QMI header
 * and payload, without QRTR padding, plus the expected request transaction.
 * A decoded reply is not a supported target until nx_wifi_select succeeds. */
NxWifiResult nx_wifi_caps(const uint8_t *message, size_t bytes, uint16_t transaction, NxWifiCaps *caps);
/* The ath12k adapter compares these fields with Linux's decoded response.
 * Returns -1 for malformed/failed responses or chip/board/SoC bits 1/2/4.
 * Only the runtime adapter can supply a missing SoC from the PCIe TCSR. */
int nx_wifi_cap_fields(const void *message, size_t bytes, unsigned transaction, unsigned fields[4]);
/* pci_id is PCI config dword 0 and tcsr is the raw TCSR_SOC_HW_VERSION.
 * AMSS precedes QMI and requires caps=NULL. All later files require the
 * an identified target. WLFW's default board ID is 0xff. */
NxWifiResult nx_wifi_select(uint32_t pci_id, uint32_t tcsr, const NxWifiCaps *caps,
                            NxWifiPart part, NxWifiFile *file);
/* Caller supplies the modem FatVolume, SHA-256 (zero on success), and scratch.
 * Only consume scratch[0..*verified) on success. No generic board fallback. */
NxWifiResult nx_wifi_read(FatVolume *volume, uint32_t pci_id, uint32_t tcsr,
                          const NxWifiCaps *caps, NxWifiPart part, NxWifiSha256 sha256,
                          uint8_t *scratch, size_t capacity, size_t *verified);

#ifdef __cplusplus
}
#endif
#endif
