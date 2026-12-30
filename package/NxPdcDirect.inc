// SPDX-License-Identifier: BSD-2-Clause-Patent
// Diagnostic only, after the terminal masked-parent experiment. The OS
// DRV owns the per-pin register (Linux 02f185df7dec). The DRV bank,
// secondary SPI configuration and all pending bits remain untouched.
// No outcome permits PAS, an IRQ unmask, an RPMh request or a DSP start.
namespace {
using NxDirectPin = nx_adsp::Pdc6;
constexpr uint32_t nxIrqParam = 0x100c;
static unsigned nxPinTrial;
struct NxDirectWindow {
    Window w{};
    ~NxDirectWindow() { unmap(w); }
};

struct NxDirectSample : NxSilentPeer {
    QcomSmemPartition part{};
    NxAdspActivity activity{};
    uint32_t cfg = 0, param = 0;
    // Only words intersecting sm8550.dtsi qcom,pdc-ranges. Never
    // export the settings of individual, unrelated interrupts.
    static constexpr uint32_t offsets[] = {0x04,0x1c,0x3c,0x40,0x44,0x4c,0x58};
    uint32_t words[7]{};
    uint64_t ms = 0;
    unsigned spis() const { return param & 255u; }
    unsigned gpios() const { return (param >> 8) & 255u; }
    bool direct() const {
        // Linux pdc_pin_is_gpio(). Check the complete 0..142 range,
        // including USB at 17 and the first mapped TLMM GPIO at 47.
        return spis() > 17 && spis() <= 47 && spis() + gpios() == 143;
    }
    unsigned ones() const {
        unsigned count = 0;
        for (auto word : words) count += word == UINT32_MAX;
        return count;
    }
    bool sameRoute(const NxDirectSample &other) const {
        if (param != other.param || !nxSamePartition(part,other.part) || !same(other)) return false;
        for (unsigned i=0; i<7; ++i) if (words[i]!=other.words[i]) return false;
        return true;
    }
};
static_assert(NxDirectSample::offsets[2]==NxDirectPin::spiOffset,"SPI486");
static NxDirectSample nxPinPrevious;
static bool nxPinVeto;

// Only under NxAuditLease. Opening a mapping includes checking the
// retained IRQ routes. A failure can mean lost ownership, so a later
// quiet sample must not make a write eligible again in this boot.
static int nxDirectReject(int error=-EBUSY) {
    nxPinVeto=true;
    nxPinPrevious={};
    return error;
}

// Called only with NxAuditLease held. Require the exact masked routes
// retained after the parent trial, not just a handler on the right IRQ.
static bool nxDirectReady() {
    return nxAuditStillReady(4) && !nxBlocked() && !nxWatchdog.tripped() &&
           __atomic_load_n(&nxParentTrial,__ATOMIC_ACQUIRE)==2 &&
           nxIpccPrimed() && nxIpccAttached && gIpcc.va && nxWdogAttached;
}
static bool nxDirectHeld() {
    nx_adsp::IrqSurvey lines{};
    uint32_t mode = 0;
    return nxDirectReady() && nxScanIrqs(lines,nxDirectReady) && lines.matches(6,6) &&
           lines.same(nxParentLines) && nxIpccStable(mode) && mode==nxIpccTrialMode &&
           !(mode & QCOM_IPCC_CLEAR_ON_RECV_RD) && nxDirectReady();
}

static bool nxDirectPeer(const QcomSmem &s, NxDirectSample &out) {
    if (!nxDirectReady() || qcom_smem_partition(&s,0,kRemotePid,&out.part) ||
        !nxDirectReady() || nx_adsp_activity_sample(&s,&out.part,&out.activity) ||
        !nxDirectReady()) return false;
    return out.observe(s,out.part) && nxDirectReady();
}
static bool nxDirectRead(NxDirectSample &out, const Window &pdc, const Window &spi, const QcomSmem &s) {
    if (!nxDirectHeld()) return false;
    for (unsigned pass=0;pass<2;++pass) {
        NxDirectSample x{};
        if (!nxDirectPeer(s,x)) return false;
        auto read=[](const Window &w, uint32_t at, uint32_t &v) {
            if (!nxDirectReady()) return false;
            v=rd(w,at);
            return nxDirectReady();
        };
        uint32_t ver=0,bank=0;
        if (!read(pdc,NxDirectPin::versionOffset,ver) || ver!=nx_adsp::Pdc3::version ||
            !read(pdc,nxIrqParam,x.param) || !read(pdc,NxDirectPin::configOffset,x.cfg) ||
            (x.cfg!=4 && x.cfg!=6) || !read(pdc,NxDirectPin::bankOffset,bank) ||
            bank!=nxParentBank || !nx_adsp::Pdc3::candidate(ver,4,bank)) return false;
        for (unsigned i=0;i<7;++i)
            if (!read(spi,x.offsets[i],x.words[i])) return false;
        if (x.words[2]!=UINT32_MAX || !nxDirectHeld()) return false;
        if (pass && (!out.sameRoute(x) || out.cfg!=x.cfg ||
                     nx_adsp_activity_compare(&out.activity,&x.activity)!=0)) return false;
        out=x;
    }
    out.ms=nxBatteryClock();
    return true;
}

struct NxDirectMap {
    NxDirectWindow main{},spi{},mem{};
    bool open(bool write) {
        const IOOptionBits ro=kIOMapInhibitCache|kIOMapReadOnly;
        return nxDirectHeld() &&
               mapWindow(mem.w,kSmem,kSmemSize,ro) && mem.w.map && mem.w.map->getLength()==kSmemSize &&
               nxDirectReady() && mapWindow(spi.w,NxDirectPin::spiBase,NxDirectPin::spiBytes,ro) &&
               nxDirectReady() && mapWindow(main.w,0xb220000,0x2000,write?kIOMapInhibitCache:ro);
    }
    bool sample(NxDirectSample &out) const {
        return nxDirectRead(out,main.w,spi.w,{mem.w.va,uint32_t(kSmemSize)});
    }
};
} // namespace

// Same manual nxprobe=7 slot, now refreshable after the parent action.
// Never grant a write from a cached status. Re-read everything at use.
static int nxDirectStatus(char *text, unsigned size) {
    if (!text || size<2) return -EINVAL;
    text[0]=0;
    NxAuditLease guard;
    if (!guard.acquired || !nxDirectReady() || !nx_online::allowed()) return -EBUSY;
    NxDirectMap mapping{};
    NxDirectSample x{};
    if (!mapping.open(false) || !mapping.sample(x)) return nxDirectReject();
    const auto &old=nxPinPrevious;
    const int delta=!old.activity.valid ? 0 : !old.sameRoute(x) ? -1 :
                    nx_adsp_activity_compare(&old.activity,&x.activity);
    const unsigned trial=__atomic_load_n(&nxPinTrial,__ATOMIC_ACQUIRE);
    if (delta || x.slave || x.cfg!=(trial==2?6u:4u) || trial==3) nxPinVeto=true;
    const int n=snprintf(text,size,
        "PDC6 masked=1 type_bits=%u enable_bit=0 wdog=71 spis=%u gpios=%u direct=%u "
        "spi_ones=%u/7 smem=%u change=%d slave=%s veto=%u applied=0",
        x.cfg,x.spis(),x.gpios(),unsigned(x.direct()),x.ones(),x.activity.present,
        delta<0 ? -1 : delta,!x.input ? "absent" : x.slave ? "busy" : "zero",unsigned(nxPinVeto));
    if (n<=0 || unsigned(n)>=size) return nxDirectReject(-EOVERFLOW);
    nxPinPrevious=x;
    return n;
}

// A distinct administrator action. Compare two observations separated
// in time. Missing/quiet SMEM cannot establish a stopped DSP. This test
// is confined to the masked AP input even when no producer is present.
extern "C" int nx_pdc_pin(int request) {
    if (!request) return int(__atomic_load_n(&nxPinTrial,__ATOMIC_ACQUIRE));
    if (request!=1) return -EINVAL;
    NxAuditLease guard;
    if (!guard.acquired || !nxDirectReady() || !nx_online::allowed()) return -EBUSY;
    if (__atomic_load_n(&nxPinTrial,__ATOMIC_ACQUIRE)) return -EALREADY;
    const auto &old=nxPinPrevious;
    if (!old.activity.valid || nxPinVeto || old.slave || old.cfg!=4 || !old.direct()) return -ENOTSUP;
    auto recent=[&]() {
        const uint64_t now=nxBatteryClock();
        return now>=old.ms && now-old.ms>=500 && now-old.ms<=30000;
    };
    if (!recent()) return -EAGAIN;
    NxDirectMap mapping{};
    if (!mapping.open(true)) return nxDirectReject();
    auto stable=[&](uint32_t cfg) {
        NxDirectSample x{};
        return mapping.sample(x) && x.cfg==cfg && !x.slave && x.sameRoute(old) &&
               !nx_adsp_activity_compare(&old.activity,&x.activity) && nxDirectHeld();
    };
    if (!stable(4) || !recent() || !nxDirectHeld()) return nxDirectReject();
    const Window &w=mapping.main.w;
    if (!nxDirectReady() || rd(w,NxDirectPin::versionOffset)!=nx_adsp::Pdc3::version ||
        !nxDirectReady() || rd(w,nxIrqParam)!=old.param ||
        !nxDirectReady() || rd(w,NxDirectPin::bankOffset)!=nxParentBank ||
        !nxDirectReady() || rd(w,NxDirectPin::configOffset)!=nx_adsp::Pdc3::high ||
        !nxDirectReady()) return nxDirectReject();
    __atomic_store_n(&nxPinTrial,1u,__ATOMIC_RELEASE);
    // Only 0x0b220128, exactly 4 -> 6. Never clear a possibly real edge,
    // retry a failed store, or rewrite a shared enable or SPI word.
    wr(mapping.main.w,NxDirectPin::configOffset,nx_adsp::Pdc3::rising);
    const bool ok=stable(6);
    __atomic_store_n(&nxPinTrial,ok?2u:3u,__ATOMIC_RELEASE);
    return ok ? 0 : -EIO;
}
