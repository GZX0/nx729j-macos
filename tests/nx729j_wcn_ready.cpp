// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "WcnFixture.inc"

static void expect(int value) {
    const auto before = gWcnLock;
    const auto sealed = nxWcnSealed;
    const unsigned power = votes, owners = gWcnOwners, windows = maps;
    const auto report = nx_wcn_drv2[0];
    for (unsigned i = 0; i < 3; ++i) {
        assert(nx_wifi_adsp_ready() == value);
        assert(gWcnLock == before && gWcnOwners == owners && votes == power);
        assert(!apps && !radio && maps == windows && releases == windows);
        assert(nxWcnSealed == sealed && nx_wcn_drv2[0] == report);
    }
}

int main() {
    native_wifi_stats[0] = 17;
    native_wifi_stats[15] = 0x110717cb;
    native_wifi_stats[20] = 0x3f;
    native_wifi_stats[21] = table[0] = 0x30000;
    native_wifi_stats[26] = table[3] = (16u << 27) | (8u << 12);
    native_wifi_stats[27] = table[0xd00 / 4] = 3;
    native_wifi_pon[9] = 0x80000400;
    native_wifi_ep[0] = 4;
    native_wifi_mhi[0] = 21;
    table[0xd28 / 4] = table[0xfc8 / 4] = table[0x1268 / 4] = 1;
    nw_wifi_stats.stage = 4;
    startup(0);
    touch = true;
    expect(0); // No owner or lock yet. The query must not create either.
    assert(!sheng_wcn_power_get(SHENG_WCN_WLAN));
    expect(1);
    omit = "nx-co"; expect(0); omit = nullptr;
    nxWcnStackStarted = 0; expect(0); nxWcnStackStarted = 1;
    touch = false; expect(0); touch = true;
    dma = false; expect(0); dma = true;
    uint32_t *fields[] = {native_wifi_stats, native_wifi_stats + 15, native_wifi_stats + 20,
                          native_wifi_pon + 9, native_wifi_ep, native_wifi_mhi};
    for (auto field : fields) {
        const auto saved = *field;
        *field = 0; expect(0); *field = saved;
    }
    current.state = 1; expect(0); current.state = NW_STA_UP;
    current.result = 1; expect(0); current.result = NW_RES_OK;
    en0 = nullptr; expect(0); en0 = "awdl"; expect(0); en0 = "en";
    unit = 1; expect(0); unit = 0;
    flags = 0; expect(0); flags = IFF_UP;
    const auto unlock = sm8550_apps_smmu_unlock;
    sm8550_apps_smmu_unlock = nullptr; expect(0); sm8550_apps_smmu_unlock = unlock;
    gWcnOwners = 0; expect(0);
    gWcnOwners = 3; expect(0);
    gWcnOwners = 1; expect(1);
    // A live disconnect following a positive query must still veto admission.
    current.state = 1; check(-EAGAIN); current.state = NW_STA_UP;
    assert(!maps && !nx_wcn_drv2[0]);
    // The query never maps DRV2; its live state is checked by the claim alone.
    table[0xd04 / 4] = 1;
    expect(1);
    check(-EBUSY);
    table[0xd04 / 4] = 0;
    expect(1);
    check(0, true);
    expect(0);
    check(-EALREADY, true);
    assert(votes == 1);
}
