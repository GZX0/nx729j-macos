/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#if defined(NX729J_WCN) && NX729J_WCN
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <IOKit/IOLib.h>
#include <libkern/crypto/sha2.h>
#include "WifiFirmware.h"
#include "NxWifiStorage.h"

static int nx_wifi_digest_matches(const uint8_t *data, size_t size, const char *expected) {
  static const char hex[] = "0123456789abcdef";
  SHA256_CTX ctx;
  uint8_t digest[32];
  SHA256_Init(&ctx);
  SHA256_Update(&ctx, data, size);
  SHA256_Final(digest, &ctx);
  for (size_t i = 0; i < sizeof digest; ++i) {
    if (hex[digest[i] >> 4] != expected[2*i] || hex[digest[i] & 15] != expected[2*i + 1]) return 0;
  }
  return 1;
}

/* The caller checks PCI and WLFW identity. Keep this profile separate from
 * modem_a. All four source files are pinned in firmware/wcn7850/manifest.json. */
int nx_wifi_linux_read(const char *name, uint8_t **data, size_t *size) {
  if (data) *data = NULL;
  if (size) *size = 0;
  if (!name || !data || !size) return EINVAL;
  const char *source = name;
  const char *digest;
  size_t expected;
  const int regdb = !strcmp(name, "regdb.bin");
  if (!strcmp(name, "amss.bin")) {
    expected = 6090816;
    digest = "43aadfd3df887f27de74020273aee484bac6a31dd53068f91baf2a9b094d6a68";
  } else if (!strcmp(name, "board.bin")) {
    expected = 88760;
    digest = "d4f92e9f11bc530d7287f346b96ad3f7e56e6ad6c12f2a0977b267a0ee274a6a";
  } else if (!strcmp(name, "m3.bin")) {
    expected = 299660;
    digest = "0e72f44df7defc269fe92dcea25d4d409046c04b77d41c510c52879b3dfc1055";
  } else if (regdb) {
    source = "board-2.bin";
    expected = 2431960;
    digest = "80886540eb297dbf729895bac3007c0e1d0623d5de0070b78baa63c9aa35fef3";
  } else return ENOENT;

  uint8_t *buffer = NULL;
  size_t length = 0;
  int error = sheng_wifi_firmware_read(source, &buffer, &length);
  if (error) return error;
  if (length != expected) error = EFTYPE;
  else if (!nx_wifi_digest_matches(buffer, length, digest)) error = EAUTH;
  else if (regdb) {
    /* The verified archive has one regulatory record. No board entries
     * from the archive are exposed through this request. */
    const size_t offset = 2407648, bytes = 24310;
    if (offset > length || bytes > length - offset ||
        !nx_wifi_digest_matches(buffer + offset, bytes,
          "ada3f31b2e57af3e7a9afd3eab7b26a8067a0132cbad3212e02bb3f1f218c459")) {
      error = EAUTH;
    } else {
      uint8_t *copy = IOMallocData(bytes);
      if (!copy) error = ENOMEM;
      else {
        memcpy(copy, buffer + offset, bytes);
        *data = copy;
        *size = bytes;
      }
    }
  } else {
    *data = buffer;
    *size = length;
    return 0;
  }
  IOFreeData(buffer, length);
  return error;
}
#endif
