/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "NxWifiFirmware.h"

/* Reference layouts: Linux v6.18.66 include/linux/soc/qcom/qmi.h and
 * drivers/net/wireless/ath/ath12k/{pci.c,qmi.c,qmi.h}. File naming follows
 * OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8550
 * 0241347436d48df011e2a6f6fe2d8740c26a379c, vendor/qcom/opensource/wlan/
 * platform/cnss2/{pci.c:4887,6345,6692, qmi.c:800}. Restrict this to the
 * A17 files actually present. These are raw CNSS files, not board-2.bin. */
static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t le32(const uint8_t *p) {
    return le16(p) | ((uint32_t)le16(p + 2) << 16);
}

/* The Linux decoder handles the other capabilities. Before allowing an
 * omitted identity field, check the actual response envelope and each
 * identity TLV. A zero-initialised C struct cannot prove success. */
static NxWifiResult parse_caps(const uint8_t *message, size_t bytes, uint16_t transaction,
                               NxWifiCaps *caps, unsigned *mask) {
    if (!message || bytes < 7 || message[0] != 2 || le16(message + 1) != transaction ||
        le16(message + 3) != 0x0024 || le16(message + 5) != bytes - 7) return NxWifiBadReply;
    NxWifiCaps target = {.board = 0xff};
    unsigned seen = 0;
    for (size_t at = 7; at < bytes;) {
        if (bytes - at < 3) return NxWifiBadReply;
        const uint8_t tag = message[at];
        const size_t n = le16(message + at + 1);
        at += 3;
        if (n > bytes - at) return NxWifiBadReply;
        const uint8_t *value = message + at;
        switch (tag) {
        case 0x02: /* common status and error */
            /* WLFW uses result for success. error is meaningful on failure. */
            if ((seen & 1) || n != 4 || le16(value)) return NxWifiBadReply;
            seen |= 1;
            break;
        case 0x10:
            if ((seen & 2) || n != 8) return NxWifiBadReply;
            target.chip = le32(value);
            target.family = le32(value + 4);
            seen |= 2;
            break;
        case 0x11:
            if ((seen & 4) || n != 4) return NxWifiBadReply;
            target.board = le32(value);
            seen |= 4;
            break;
        case 0x12:
            if ((seen & 8) || n != 4) return NxWifiBadReply;
            target.soc = le32(value);
            seen |= 8;
            break;
        default:
            if (tag < 0x10) return NxWifiBadReply;
            break; /* Do not copy or expose any other capabilities. */
        }
        at += n;
    }
    if (!(seen & 1)) return NxWifiBadReply;
    *caps = target;
    *mask = seen >> 1;
    return NxWifiOk;
}

int nx_wifi_cap_fields(const void *message, size_t bytes, unsigned transaction, unsigned fields[4]) {
    NxWifiCaps caps;
    unsigned mask;
    if (!fields || transaction > 0xffff ||
        parse_caps(message, bytes, (uint16_t)transaction, &caps, &mask) != NxWifiOk) return -1;
    fields[0] = caps.chip;
    fields[1] = caps.family;
    fields[2] = caps.board;
    fields[3] = caps.soc;
    return (int)mask;
}

NxWifiResult nx_wifi_caps(const uint8_t *message, size_t bytes, uint16_t transaction, NxWifiCaps *caps) {
    if (!caps) return NxWifiBadInput;
    *caps = (NxWifiCaps){0};
    NxWifiCaps target;
    unsigned mask;
    if (parse_caps(message, bytes, transaction, &target, &mask) != NxWifiOk ||
        (mask & 5) != 5) return NxWifiBadReply;
    *caps = target;
    return NxWifiOk;
}

/* A17 modem.img image/kiwi inventory. Index is the actual hexadecimal
 * board suffix, never the record position in a board-2.bin archive. */
static const char *const board_hash[] = {
    [0x01] = "e97919d443b7811df05bc16b0fb8160d8afea269c55564631e7b5598a8461632",
    [0x02] = "d2716557f2a7d88e3af3cb196dfda3475365abf5b16e28000e98764d839aa8bb",
    [0x03] = "ac6e788c07f5ca0148a1033f2624a699cafc63a563c12f76b6329626ef39ebe6",
    [0x04] = "b7a81c3b27204b1b9ea82ca73f96462cfd35e1c74e0f5eb93fab45a43e1ad5b1",
    [0x07] = "8494aa2d3643643d4255cc17b985d02429d9b6fb8f2ac5d2efdc0dde47e34617",
    [0x08] = "4202a1a2271a61878040294aec4f8f9e9df262439f1205e7510932163f9c7661",
    [0x09] = "26aa5d95859a242f43f276c1f2c8945d77b86539e49e9893976bb6702906ef7e",
    [0x0a] = "28d82808a1503eaea6bf7c3b0793293402b052750ebcc47f6c1bf6e2269251e6",
    [0x0b] = "0096499f67df13b5b4d3b4b25739f8d490841ff7d2edad077080c6296951c140",
    [0x0c] = "2ed5b83be3e61c3b07f44590c81fdaeb60677a7ede4ff6d4983cdd58ed375f6d",
    [0x0d] = "48343bb3aa818d40e6297395b9c921e202ca49658d895f7ae149dbc3c26d7be6",
    [0x0e] = "87606eaa00dff4604651f0c16a941b3ebca8aa73a468f8847323d9a2b726b43c",
    [0x0f] = "2b6bdd697a6060e674b9c01bf3ff5ac05d28794c94226eb7a45a0fa1e0bcd3c6",
    [0x10] = "fd79b58f7656698f057845270de768b1426e104429a738fb7b2dfec0f2039d44",
    [0x11] = "15b9d4bb75e332ff8df3c2bbe24447fb825342ab2caee1686fd1fc494bd80c64",
    [0x12] = "d34bd75b1589febdea3f49b0603e5ebd098e5587b78891814cf9d3baf57a503e",
    [0x13] = "a8b85fcde9397899bab7c32b1a400986ec9814a95be316d16dac1c2a0edd836a",
    [0x14] = "95bbe8ca1c120f69cf22b2e59c0d1adb2fc2124d123f4dbf6b7ff79aa37cb41e",
    [0x15] = "0a4eeca34fa43a40ec94bd0f1ae38132f4ffb3100806eb926caf62a2f6b7a51d",
    [0x16] = "5ce302fcbc4f694fd7f2ad2efe0236a832b6388cd6e2ae45fbfed1ab9d23be7c",
    [0x17] = "83f0c2acd1cbf6dac307fb1ee622d69de049f790557500a5b1a9a13d1c35b12f",
    [0x18] = "d293bb87bd4f529aebb9fb5e9bc484ca20cfa458565c4222c13d611c6ab54795",
    [0x19] = "8d4e850a5c84e5f238d9ae233ff490470d1b3bc3f060eb8ff9b743ce89b2f548",
    [0x1a] = "6d0b6ad1ea341cce4fe2b8bd1f36b6689de31200896fb60eb74585756f3d15b0",
    [0x1b] = "0fc987948ce04a628513252ffffe6489662b2c5465b6d7b031ec6303ec00d418",
    [0x1c] = "1719900f238e9d367dc6958d4127f903b3aad63805f90fd9e0f36971bcf20b29",
    [0x1d] = "386505acacb1e11c84eb9e536e42f694bf934a47c8534b1e2fe28c6cdf646833",
    [0x1e] = "554c5311502511f73bfbf67a2880673d877f073bf3c4c233d26cb22bd1159f8c",
    [0x1f] = "da7c6db2415893311b22bbc41d0cb351f17cd51e166ce19e2f9c9b7f5ea6079f",
    [0x20] = "1d510a7e5fc776c61dbcbe10177d17956a69e1988546eb816f1a437f8d9e63dc",
    [0x21] = "5cd770372596638086a0d4b1476ee2f0421c2a18709c2cb0403f20fbc70a16b4",
    [0x22] = "cdffcdd7cfa6d7cd33145fc105c95aaff16106229a82dacedb61a197ec3e7c99",
    [0x23] = "f32814a3c45ce48210105c1e86bd9493814e8782a78bf8f0f6109ddea9cbc2a1",
    [0x24] = "40dc964cd8d85375a6c2d94ec61256373f0cb81ef3566a7aa26743f27e811abd",
    [0x25] = "5944b1337e32d561e43f863740b358c3c449057f35605601900cc45f77478799",
    [0x26] = "6f5fd9c59ad5b63633c26f222d19803c249ee1945b257dd70a227175d3d6f1b3",
    [0x27] = "4e94959036ab1527198aaa5f3677694fb5a2f24019bbf9b0ce4bc772b4252362",
    [0x28] = "bd700dea756c56a4f059d2892bc5f8cfd8c00de879706f5f2a975e70212fe537",
    [0x29] = "d0e29ccf59c5e040022a009ed7568b7795592f43bddb99b204569d9af83747bc",
    [0x2a] = "257fb1978c93d7591e55d2effc911ae37745efee30c1e136b6cc5bc1df008b38",
    [0x2b] = "3b28d91f5c1d8b6f98bfc26f137a9b97eec0b1b8b3652ea0b6cf4f7b2526ed0e",
    [0x2c] = "e52694ef8c8950817340ca8add19ad7e9241f4234c3e79233ada21529e24718b",
    [0x2d] = "5f9ecfbb4120342cb4ce9b39a3f46c4559054dfc9f3bdb77943744b900c102b0",
    [0x2e] = "f4dc43cffcef05809a7c1acaabc8f14e050a3dc0b03129694a07299394e3e4da",
    [0x2f] = "8095b7b5da98f2b3c174e2e04a63b52717f04d859e5ecc6cdf7e548158f8fadf",
    [0x30] = "c9d698c3461fd3aecd1d7ac3ad4f040b86d55376134be577e088d11a3aaf5779",
    [0x31] = "80bfbb9fa5c7217f203d6ae6991d4a63c70a7cb6648f2f80f31b87dde361335c",
    [0x32] = "2296b61f3ee5e6958289061e6a879f1f2f3e675e73c6b598bca570ceb138e1da",
    [0x33] = "99147d085c7e46bf39982e1dba1475f455c68f63aafbacd558d6da44108a1150",
    [0x34] = "d0aeae1bcea0a090ecf17b236b4ce5f1e6c008e4706fb67686b6d2bfe9d4376a",
    [0x35] = "36cc4e5d07fe643c7d637ee05b9e269d8238890acc5bfd729d7f11b5e98a5c55",
    [0x36] = "dcd5410a6380f062205b38900e36b303601488ad3b19e6200305f751d9c9b46e",
    [0x39] = "2bf047c77a52be5e839464d24e31137feab7f4198ff8dd860fd332c5e04b5c6d",
    [0x3c] = "435c44f27452bba7b05991bf0d1d630ceda1eff51fde74915552e9db77af9787",
};
static const char hex[] = "0123456789abcdef";
static const NxWifiFile amss = {"image/kiwi/amss20.bin", NX_WIFI_AMSS_BYTES};
static const char amss_hash[] = "4f09259944bb6cb41527a41a531bf69b43a7b271dc14d98e2a4208aa5d699117";

static NxWifiResult resolve(uint32_t pci_id, uint32_t tcsr, const NxWifiCaps *caps,
                            NxWifiPart part, NxWifiFile *file, const char **hash) {
    *file = (NxWifiFile){0};
    /* ath12k accepts WCN7850 HW major 2. The minor revision is not a file
     * selector. Do not infer the version from the host SM8550 or its DT. */
    if (pci_id != 0x110717cb || ((tcsr >> 8) & 15) != 2) return NxWifiUnknownChip;
    if (part == NxWifiAmss) {
        if (caps) return NxWifiBadInput;
        *file = amss;
        *hash = amss_hash;
        return NxWifiOk;
    }
    if (!caps || (part != NxWifiRegdb && part != NxWifiBdf && part != NxWifiPhy)) return NxWifiBadInput;
    /* Reference QMI tuple: github.com/qualcomm-linux/qcom-linux-testkit/pull/423.
     * This is a candidate profile, not an observation of the user's device.
     * chip & 0x10 would require bdwlang, which the A17 kiwi directory lacks. */
    if (caps->chip != 2 || caps->family != 4 || caps->soc != 0x40170200) return NxWifiUnknownChip;
    const uint32_t id = caps->board;
    /* CNSS2 qmi.c selects bdwlan.elf only for the full default ID. Never
     * retry a missing or rejected numbered file with the default file. */
    if (id != 0xff && (id >= sizeof board_hash / sizeof board_hash[0] || !board_hash[id]))
        return NxWifiUnknownBoard;
    if (part == NxWifiRegdb) {
        *file = (NxWifiFile){"image/kiwi/regdb.bin", 24278};
        *hash = "b7988e3e1c33b1866f6288dd82a9f828fb9fa327407479c43080007cd4730288";
    } else if (part == NxWifiBdf && id == 0xff) {
        *file = (NxWifiFile){"image/kiwi/bdwlan.elf", 88704};
        *hash = "455fe7ba35276756cfd146c79d0fe9a0f2e31831da0e80bfc3fd9730e4a24122";
    } else if (part == NxWifiBdf) {
        *file = (NxWifiFile){"image/kiwi/bdwlan.e", 88792};
        const size_t n = sizeof("image/kiwi/bdwlan.e") - 1;
        file->path[n] = hex[id >> 4];
        file->path[n + 1] = hex[id & 15];
        *hash = board_hash[id];
    } else {
        *file = (NxWifiFile){"image/kiwi/phy_ucode20.elf", 299660};
        *hash = "a60dc06d1ea3ab393c7b727b19b86897c8b0a6cb0beb49e204c2f5ad54e141e3";
    }
    return NxWifiOk;
}

NxWifiResult nx_wifi_select(uint32_t pci_id, uint32_t tcsr, const NxWifiCaps *caps,
                            NxWifiPart part, NxWifiFile *file) {
    if (!file) return NxWifiBadInput;
    const char *hash;
    return resolve(pci_id, tcsr, caps, part, file, &hash);
}

/* A17 ELF32 layouts. AMSS has two metadata headers before PT_LOAD.
 * Preserve trailers and metadata: the digest covers the entire file. */
static int valid_elf(const uint8_t *p, size_t bytes, NxWifiPart part) {
    const unsigned count = part == NxWifiAmss ? 23 : 1;
    if (bytes < 52 + 32 * count || le32(p) != 0x464c457f || p[4] != 1 || p[5] != 1 ||
        p[6] != 1 || le16(p + 16) != 2 || le16(p + 18) != (part == NxWifiPhy ? 3 : 40) ||
        le32(p + 20) != 1 || le32(p + 28) != 52 || le16(p + 40) != 52 ||
        le16(p + 42) != 32 || le16(p + 44) != count) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t *ph = p + 52 + 32 * i;
        const uint32_t type = le32(ph), at = le32(ph + 4), size = le32(ph + 16);
        if (at > bytes || size > bytes - at) return 0;
        if (part == NxWifiAmss && i < 2) {
            if (type != 0) return 0;
        } else if (type != 1 || size > le32(ph + 20)) return 0;
        if (part == NxWifiBdf && (at != 1024 || size != 87040)) return 0;
        if (part == NxWifiPhy && (at != 4096 || size != 294912)) return 0;
    }
    return 1;
}

static NxWifiResult read_verified(FatVolume *volume, NxWifiFile file, const char *hash,
                                  NxWifiPart part, NxWifiSha256 sha256, uint8_t *scratch,
                                  size_t capacity, size_t *verified) {
    if (!verified) return NxWifiBadInput;
    *verified = 0;
    if (!volume || !sha256 || !scratch) return NxWifiBadInput;
    if (capacity < file.bytes) return NxWifiBadSize;
    FatFile entry;
    if (fat_open(volume, file.path, &entry) || entry.directory) return NxWifiReadError;
    if (entry.size != file.bytes) return NxWifiBadSize;
    if (fat_read(volume, &entry, 0, scratch, file.bytes)) return NxWifiReadError;
    if (part != NxWifiRegdb && !valid_elf(scratch, file.bytes, part)) return NxWifiBadElf;
    uint8_t digest[32] = {0};
    if (sha256(scratch, file.bytes, digest)) return NxWifiBadDigest;
    for (size_t i = 0; i < sizeof digest; ++i) {
        if (hex[digest[i] >> 4] != hash[2*i] || hex[digest[i] & 15] != hash[2*i+1])
            return NxWifiBadDigest;
    }
    *verified = file.bytes;
    return NxWifiOk;
}

NxWifiResult nx_wifi_read_candidate(FatVolume *volume, NxWifiSha256 sha256,
                                    uint8_t *scratch, size_t capacity, size_t *verified) {
    return read_verified(volume, amss, amss_hash, NxWifiAmss, sha256, scratch, capacity, verified);
}

NxWifiResult nx_wifi_read(FatVolume *volume, uint32_t pci_id, uint32_t tcsr,
                          const NxWifiCaps *caps, NxWifiPart part, NxWifiSha256 sha256,
                          uint8_t *scratch, size_t capacity, size_t *verified) {
    if (!verified) return NxWifiBadInput;
    *verified = 0;
    if (!volume || !sha256 || !scratch) return NxWifiBadInput;
    NxWifiFile file;
    const char *hash;
    const NxWifiResult rc = resolve(pci_id, tcsr, caps, part, &file, &hash);
    if (rc != NxWifiOk) return rc;
    return read_verified(volume, file, hash, part, sha256, scratch, capacity, verified);
}
