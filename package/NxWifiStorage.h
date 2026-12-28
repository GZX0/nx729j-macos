/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef NX_WIFI_STORAGE_H
#define NX_WIFI_STORAGE_H
#include "NxWifiFirmware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Synchronous thread-context reads from NX729J A17 modem_a. Success
 * transfers one complete verified file to the caller. Release with
 * IOFreeData(*bytes, *size). Failure returns positive errno and NULL/0. */
int nx_wifi_storage_read(uint32_t pci, uint32_t tcsr, const NxWifiCaps *caps,
                         NxWifiPart part, uint8_t **bytes, size_t *size);

/* Preflight only. A matching A17 AMSS digest does not establish chip
 * compatibility. Keep this candidate in host memory until the caller
 * separately verifies the live PCI ID and TCSR revision. */
int nx_wifi_amss_stage(uint8_t **bytes, size_t *size);

/* Separate pinned linux-firmware profile in the Data addon. Same ownership
 * and errno conventions as nx_wifi_storage_read. Caller checks identity. */
int nx_wifi_linux_read(const char *name, uint8_t **data, size_t *size);

#ifdef __cplusplus
}
#endif
#endif
