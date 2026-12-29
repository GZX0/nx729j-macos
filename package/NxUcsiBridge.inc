// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in AdspProbe.cpp in the NX729J branch. Sysctl callers can only
// enqueue a single query. All GLINK calls stay on the existing ADSP worker.
static nx_ucsi::View nxPortView{};
static bool nxPortPending;
static uint64_t nxPortRequestedAt;
// A previously valid slave-kernel entry went missing or changed slots.
// Invalidate all published snapshots together, including an unsent request.
static void nxBatteryInterrupted() {
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    const auto port = gNxBattery.interrupted();
    IOLockLock(lock);
    nxPortPending = false;
    nxPortView = port;
    nxAltReading = {};
    nxBatteryReading = nx_battery::Reading::capture(gNxBattery.report);
    IOLockUnlock(lock);
}
// Reserve one second for the worker and four for UCSI before refresh.
static unsigned nxPortWindow(uint64_t now) {
    constexpr uint64_t limit = nx_battery::Sample::refreshMs - nx_ucsi::Query::budgetMs - 1000;
    if (nxBatteryReading.phase != nx_battery::Sample::Complete ||
        now < nxBatteryReading.sampledMs || now - nxBatteryReading.sampledMs >= limit) return 0;
    return unsigned(limit - (now - nxBatteryReading.sampledMs));
}

extern "C" int nx_ucsi_submit(void) {
    if (nx_battery_request(0) != 3) return -ENOTSUP;
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return -ENOTSUP;
    const auto now = nxBatteryClock();
    IOLockLock(lock);
    int rc = 0;
    if (nxPortPending || nxPortView.phase == nx_ucsi::View::Running) rc = -EBUSY;
    else if (nxPortView.phase == nx_ucsi::View::Failed) rc = -EIO;
    else if (nxPortView.phase == nx_ucsi::View::Offline || !nxPortWindow(now))
        rc = -EAGAIN;
    else {
        nxPortRequestedAt = now;
        nxPortPending = true;
    }
    IOLockUnlock(lock);
    return rc;
}

// The timer ticks at most 250 ms apart during periodic sampling.
// Don't issue a stale queued command after a worker stall.
static void nxPortService() {
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return;
    const auto now = nxBatteryClock();
    IOLockLock(lock);
    const bool pending = nxPortPending;
    const bool take = pending && now >= nxPortRequestedAt && now - nxPortRequestedAt < 1000;
    if (take) nxPortView.phase = nx_ucsi::View::Running;
    if (pending) nxPortPending = false;
    IOLockUnlock(lock);
    auto view = gNxBattery.connector(gGlink, take);
    IOLockLock(lock);
    if (nxBatteryReading.phase == nx_battery::Sample::Stopped) view = {};
    nxPortView = view;
    IOLockUnlock(lock);
}

static nx_ucsi::View nxPortCopy(bool &pending, unsigned *window=nullptr) {
    pending = false;
    if (window) *window = 0;
    auto *lock = __atomic_load_n(&nxBatteryLock, __ATOMIC_ACQUIRE);
    if (!lock) return {};
    const auto now = nxBatteryClock();
    IOLockLock(lock);
    auto view = nxPortView;
    pending = nxPortPending;
    if (window) *window = nxPortWindow(now);
    IOLockUnlock(lock);
    return view;
}
extern "C" bool nx_ucsi_connection(uint32_t *generation, uint32_t *status) {
    bool pending;
    const auto v = nxPortCopy(pending);
    if (pending || !generation || !status || !v.fresh(nxBatteryClock())) return false;
    *generation = v.generation;
    *status = v.status;
    return true;
}
extern "C" int nx_ucsi_text(char *buf, size_t size) {
    bool pending;
    unsigned window;
    const auto v = nxPortCopy(pending, &window);
    const auto now = nxBatteryClock();
    if (pending || !v.fresh(now))
        return snprintf(buf, size, "ucsi=%s gen=%u version=%04x err=%u window_ms=%u",
                        pending ? "pending" : v.name(now), v.generation, v.version, v.error, window);
    return snprintf(buf, size, "ucsi=ready gen=%u version=%04x status=%08x age_ms=%u window_ms=%u",
                    v.generation, v.version, v.status, unsigned(now-v.sampled), window);
}
