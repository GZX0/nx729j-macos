/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "NxBtFirmware.h"

/* Wire layouts and ROM/board filename convention: Linux v6.18.66
 * drivers/bluetooth/btqca.{c,h}, qca_read_soc_version, qca_read_fw_board_id,
 * qca_uart_setup and qca_get_nvm_name_by_board. Only the A17 Hamilton 2.0
 * profile below is supported. A filename alone cannot identify a controller.
 * See github.com/zensanp/linux-book4-edge/issues/5 and
 * github.com/qualcomm-linux/kernel/issues/1448 for distinct tuples requesting
 * the same hmtbtfw20.tlv. The NX729J tuple is still to be measured. */
static uint16_t u16le(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t u32le(const uint8_t *p) {
    return u16le(p) | ((uint32_t)u16le(p + 2) << 16);
}

NxBtResult nx_bt_version(const uint8_t *reply, size_t bytes, NxBtVersion *version) {
    if (!version) return NxBtBadInput;
    *version = (NxBtVersion){0};
    if (!reply || bytes != 15 || reply[0] || reply[1] != 0x19) return NxBtBadReply;
    /* The reserved/length byte preceding the 12-byte version is skipped by Linux. */
    const NxBtVersion v = {u32le(reply + 3), u32le(reply + 11), u16le(reply + 9), u16le(reply + 7)};
    if (!v.product || !v.soc || !v.rom) return NxBtBadReply;
    *version = v;
    return NxBtOk;
}

NxBtResult nx_bt_board(const uint8_t *reply, size_t bytes, uint16_t *board) {
    if (!board) return NxBtBadInput;
    *board = 0;
    if (!reply || bytes != 5 || reply[0] || reply[1] != 0x23) return NxBtBadReply;
    /* This field is big-endian, unlike the version reply. */
    const uint16_t id = (uint16_t)(((uint16_t)reply[3] << 8) | reply[4]);
    if (!id || id == 0xffff) return NxBtUnknownBoard;
    *board = id;
    return NxBtOk;
}

/* Digests from the A17 bluetooth.img inventory. Each listed ID has its own
 * filename, including entries that happen to contain identical bytes. */
typedef struct {
    uint32_t bytes;
    const char *sha256;
    uint16_t boards[18];
} A17Blob;
static const A17Blob patch =
    {220428, "472d33520e92fa8f3ec5df2fdffeb62b2530e6d0c1c40c80c4af8affaf7f28df", {0}};
static const A17Blob nvms[] = {
    {9036, "2914d988fbe6d3ebefe033c09a74495a00f4d9573f3d2d5bcfcb64b03a374d5a",
     {0x17,0x18,0x29,0x30,0x31,0x35}},
    {9036, "40ef30daaaf9e9d58bedc7d27825a35894ff3ce3a1f5f5160b675ae73f4ef471", {0x39}},
    {9036, "b05fb7c0c113d9ee9d93ae68ab67d6a82a84f7c162444bba7a0553c2b1e7dbbd",
     {0x16,0x19,0x1f,0x20,0x22,0x23,0x24,0x2a,0x2b,0x2c,0x2d,0x2f,0x32,0x33,0x34,0x37,0x38}},
    {9084, "c8ad459c4ff83d8d70be9cbab51638fb0e65c47c3d1b4ddc57376533fa6a51ad", {0x14,0x1e,0x21}},
    {9084, "d15ed250d83a732e4cd6f4228fbcdd0f145eabef9a32b95d8021fa0cd4d5b770",
     {0x3b,0x105,0x107,0x10b,0x10d,0x10f,0x112,0x113}},
    {9153, "0f83bf48f6ce886e36c7c68f202704769056bbac1cf19860963657a17e9a6aed", {0x104}},
    {9153, "37f5240544f30669ecd1fd918fa6cc71eb143bddbdd7b470259aed678b725741",
     {0x106,0x108,0x109,0x10a,0x10c,0x10e,0x110,0x111}},
    {9564, "e2cd17ca818b84ed9f0994e8df63034da84427039ef6b8e3b340ab1bea677366", {0x2e}},
};
static const char hex[] = "0123456789abcdef";

static const A17Blob *find_nvm(uint16_t board) {
    if (!board) return NULL;
    for (size_t i = 0; i < sizeof nvms / sizeof nvms[0]; ++i) {
        const A17Blob *nvm = &nvms[i];
        for (size_t j = 0; j < sizeof nvm->boards / sizeof nvm->boards[0] && nvm->boards[j]; ++j)
            if (nvm->boards[j] == board) return nvm;
    }
    return NULL;
}

NxBtResult nx_bt_select(const NxBtVersion *version, NxBtPart part, uint16_t board, NxBtFile *file) {
    if (!file) return NxBtBadInput;
    *file = (NxBtFile){0};
    if (!version || (part != NxBtPatch && part != NxBtNvm)) return NxBtBadInput;
    /* Require the entire tuple before applying Linux's %02x ROM suffix.
     * ROM 0x0200 maps to 20. Mask collisions such as 0x0210 are rejected.
     * The 1.0 patch has no confirmed SoC tuple here. */
    if (version->product != 0x19 || version->soc != 0x40170200 || version->rom != 0x0200)
        return NxBtUnknownChip;
    if (part == NxBtPatch) {
        if (board) return NxBtBadInput;
        *file = (NxBtFile){"image/hmtbtfw20.tlv", patch.bytes};
    } else {
        const A17Blob *nvm = find_nvm(board);
        if (!nvm) return NxBtUnknownBoard;
        *file = (NxBtFile){"image/hmtnv20.b", nvm->bytes};
        size_t n = sizeof("image/hmtnv20.b") - 1;
        if (board >= 0x1000) file->path[n++] = hex[board >> 12];
        if (board >= 0x100) file->path[n++] = hex[(board >> 8) & 15];
        file->path[n++] = hex[(board >> 4) & 15];
        file->path[n] = hex[board & 15];
    }
    return NxBtOk;
}

/* These checks describe this exact A17 format, not all QCA TLV variants.
 * Data is immutable. Do not inspect or return the contents of NVM tags. */
static int valid_tlv(const uint8_t *p, size_t bytes, NxBtPart part, const NxBtVersion *v) {
    if (bytes < 4 || p[0] != part || (u32le(p) >> 8) != bytes - 4) return 0;
    if (part == NxBtPatch) {
        return bytes >= 72 && u32le(p + 4) == bytes - 36 && u32le(p + 8) == bytes - 72 &&
               p[12] == 1 && p[13] == 0 && p[14] == 3 &&
               u16le(p + 16) == v->product && u16le(p + 18) == v->rom && u16le(p + 20) == 0x587b;
    }
    uint16_t last = 0;
    unsigned required = 0;
    for (size_t at = 4; at < bytes;) {
        if (bytes - at < 12) return 0;
        const uint16_t id = u16le(p + at), size = u16le(p + at + 2);
        if (!size || size > bytes - at - 12 || id <= last) return 0;
        last = id;
        if (id == 2 && size == 6) required |= 1;
        if (id == 17 && size >= 3) required |= 2;
        if (id == 27 && size >= 1) required |= 4;
        at += 12 + size;
    }
    return required == 7;
}

NxBtResult nx_bt_read(FatVolume *volume, const NxBtVersion *version, NxBtPart part,
                      uint16_t board, NxBtSha256 sha256, uint8_t *scratch,
                      size_t capacity, size_t *verified) {
    if (!verified) return NxBtBadInput;
    *verified = 0;
    if (!volume || !sha256 || !scratch) return NxBtBadInput;
    NxBtFile file;
    const NxBtResult rc = nx_bt_select(version, part, board, &file);
    if (rc != NxBtOk) return rc;
    if (capacity < file.bytes) return NxBtBadSize;
    FatFile entry;
    if (fat_open(volume, file.path, &entry) || entry.directory) return NxBtReadError;
    if (entry.size != file.bytes) return NxBtBadSize;
    if (fat_read(volume, &entry, 0, scratch, file.bytes)) return NxBtReadError;
    if (!valid_tlv(scratch, file.bytes, part, version)) return NxBtBadTlv;
    const A17Blob *blob = part == NxBtPatch ? &patch : find_nvm(board);
    uint8_t digest[32] = {0};
    if (!blob || sha256(scratch, file.bytes, digest)) return NxBtBadDigest;
    for (size_t i = 0; i < sizeof digest; ++i) {
        if (hex[digest[i] >> 4] != blob->sha256[2*i] ||
            hex[digest[i] & 15] != blob->sha256[2*i + 1]) return NxBtBadDigest;
    }
    *verified = file.bytes;
    return NxBtOk;
}

NxBtResult nx_bt_inventory(FatVolume *volume, NxBtSha256 sha256, uint8_t *scratch,
                           size_t capacity, unsigned *files) {
    if (!files) return NxBtBadInput;
    *files = 0;
    // This is the manifest version, never passed to Session or qbt_boot.
    const NxBtVersion manifest = {0x19, 0x40170200, 0x0200, 0};
    size_t bytes = 0;
    NxBtResult rc = nx_bt_read(volume, &manifest, NxBtPatch, 0, sha256, scratch, capacity, &bytes);
    if (rc != NxBtOk) return rc;
    ++*files;
    for (size_t i = 0; i < sizeof nvms / sizeof nvms[0]; ++i) {
        const A17Blob *nvm = &nvms[i];
        for (size_t j = 0; j < sizeof nvm->boards / sizeof nvm->boards[0] && nvm->boards[j]; ++j) {
            rc = nx_bt_read(volume, &manifest, NxBtNvm, nvm->boards[j], sha256, scratch, capacity, &bytes);
            if (rc != NxBtOk) return rc;
            ++*files;
        }
    }
    return NxBtOk;
}
