// SPDX-License-Identifier: BSD-2-Clause-Patent
// ADSP worker only. Domain, lookup, sample and release traffic must never
// outlive its window in the general queue. Give queued QRTR work priority.
int nxSensorSendNow(const uint8_t *data, uint32_t length) {
    if (!gClientLock || !nxWatchdogOK() || !nxWatchdog.allowClients() ||
        nxSmp2pPaused || gGlink.broken || !gGlinkStarted) return QcomGlinkNotOpen;
    QcomGlinkChannel *target = nullptr;
    bool busy = false;
    IOLockLock(gClientLock);
    for (unsigned i = 0; i < gClientCount; ++i) {
        const auto &c = gClients[i];
        if (strcmp(c.name,"IPCRTR")) continue;
        if (target || !c.glink || !c.glink->up || c.glink->context != &c) {
            target = nullptr;
            break;
        }
        target = c.glink;
        busy = c.count != 0;
    }
    IOLockUnlock(gClientLock);
    if (!target) return QcomGlinkNotOpen;
    if (busy) return QcomGlinkAgain;
    return qcom_glink_send(&gGlink, target, data, length);
}
