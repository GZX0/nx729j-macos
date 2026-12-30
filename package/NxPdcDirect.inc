// SPDX-License-Identifier: BSD-2-Clause-Patent
// Diagnostic only, after the terminal masked-parent experiment. The OS
// DRV owns the per-pin register (Linux 02f185df7dec). A separate opt-in
// SPI486 trial follows the A17 IRQ controller's masked edge selection.
// The DRV bank and all pending bits remain untouched.
// No outcome permits PAS, an IRQ unmask, an RPMh request or a DSP start.
extern "C" int armcpu_nx_pdc_guard(void (*)(void *), int (*)(void *), void *);
extern "C" int nx_pdc_spi(int);
namespace {
using NxDirectPin = nx_adsp::Pdc6;
constexpr uint32_t nxIrqParam = 0x100c;
constexpr uint32_t nxSpiRising = UINT32_MAX & ~NxDirectPin::spiMask;
static_assert(NxDirectPin::spiBase+NxDirectPin::spiOffset==0x1740012c &&
              nxSpiRising==0xffffffbf, "A17 qcom-pdc SPI486");
static unsigned nxPinTrial, nxSpiTrial;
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
    bool guarded = false;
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
    // All 143 mapped inputs from qcom,pdc-ranges. Holes do not have a
    // prescribed reset value. Compare only the mapped bits, plus the
    // independent three-full-word observation on this board. Neither
    // a single all-ones read nor this pattern alone authorizes a write.
    unsigned missing() const {
        constexpr uint32_t covered[] = {0x80000000,0xf8000000,0xffffffff,0xffffffff,
                                        0x3fffffff,0xfffffffe,0x00fff000};
        unsigned count=0;
        for (unsigned i=0;i<7;++i) {
            // Exclude our own bit so the count survives a successful change.
            uint32_t low=covered[i] & ~words[i];
            if (i==2) low&=~NxDirectPin::spiMask;
            while (low) {low&=low-1; ++count;}
        }
        return count;
    }
    bool layout() const {
        return spis()==47 && gpios()==96 && (words[2]==UINT32_MAX || words[2]==nxSpiRising) &&
               ones()+(words[2]==nxSpiRising?1u:0u)==3 && !missing();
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
static bool nxDirectRead(NxDirectSample &out, const Window &pdc, const Window &spi, const QcomSmem &s,
                         bool edge) {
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
        if (x.words[2]!=(edge ? nxSpiRising : UINT32_MAX) || !nxDirectHeld()) return false;
        if (pass && (!out.sameRoute(x) || out.cfg!=x.cfg ||
                     nx_adsp_activity_compare(&out.activity,&x.activity)!=0)) return false;
        out=x;
    }
    out.ms=nxBatteryClock();
    return true;
}

struct NxDirectMap {
    NxDirectWindow main{},spi{},mem{};
    enum Access { Observe, Pin, Spi };
    bool open(Access access) {
        const IOOptionBits ro=kIOMapInhibitCache|kIOMapReadOnly;
        return nxDirectHeld() &&
               mapWindow(mem.w,kSmem,kSmemSize,ro) && mem.w.map && mem.w.map->getLength()==kSmemSize &&
               nxDirectReady() && mapWindow(spi.w,NxDirectPin::spiBase,NxDirectPin::spiBytes,
                                             access==Spi?kIOMapInhibitCache:ro) &&
               nxDirectReady() && mapWindow(main.w,0xb220000,0x2000,access==Pin?kIOMapInhibitCache:ro);
    }
    bool sample(NxDirectSample &out, bool edge=false) const {
        return nxDirectRead(out,main.w,spi.w,{mem.w.va,uint32_t(kSmemSize)},edge);
    }
};

// ArmCpu holds the registration lock across this callback. No recursive
// IRQ query, sleep, allocation, mapping or SMC is permitted under it.
struct NxSpiCheck {
    const NxDirectMap &map;
    const NxDirectSample &baseline;
    bool write;
    bool attempted = false;
    int result = 0;

    bool current(uint32_t expected) const {
        const auto &main=map.main.w;
        uint32_t mode=0;
        if (!nxDirectReady() || !nxIpccStable(mode) || mode!=nxIpccTrialMode ||
            (mode & QCOM_IPCC_CLEAR_ON_RECV_RD)) return false;
        for (unsigned i=0;i<7;++i)
            if (i!=2 && (!nxDirectReady() || rd(map.spi.w,baseline.offsets[i])!=baseline.words[i]))
                return false;
        return nxDirectReady() && rd(main,NxDirectPin::versionOffset)==nx_adsp::Pdc3::version &&
               nxDirectReady() && rd(main,nxIrqParam)==baseline.param &&
               nxDirectReady() && rd(main,NxDirectPin::configOffset)==nx_adsp::Pdc3::rising &&
               nxDirectReady() && rd(main,NxDirectPin::bankOffset)==0 &&
               nxDirectReady() && rd(map.spi.w,NxDirectPin::spiOffset)==expected && nxDirectReady();
    }
    static int locked(void *ctx) {
        auto &c=*static_cast<NxSpiCheck *>(ctx);
        const auto &ref=c.baseline;
        if (c.attempted || !c.current(ref.words[2])) return -EBUSY;
        if (!c.write) return 0;
        // The registration lock may have contended since the outer
        // snapshot. Recheck the bounded, read-only SMEM view in place.
        NxDirectSample peer{};
        if (!nxDirectPeer({c.map.mem.w.va,uint32_t(kSmemSize)},peer) ||
            !nxSamePartition(peer.part,ref.part) || !peer.same(ref) || peer.slave ||
            nx_adsp_activity_compare(&ref.activity,&peer.activity) ||
            !ref.guarded || !ref.layout() || ref.words[2]!=UINT32_MAX ||
            nxParentBank || nxPinVeto || !c.current(UINT32_MAX)) return -EBUSY;
        const uint64_t now=nxBatteryClock();
        if (now<ref.ms || now-ref.ms<500 || now-ref.ms>30000 ||
            !nxDirectReady() || rd(c.map.spi.w,NxDirectPin::spiOffset)!=ref.words[2] ||
            !nxDirectReady()) return -EBUSY;
        // Exactly one 32-bit store. A17 clears bit 6 when selecting an
        // edge. Do not replay the old word on any postcondition failure.
        c.attempted=true;
        wr(c.map.spi.w,NxDirectPin::spiOffset,ref.words[2] & ~NxDirectPin::spiMask);
        return c.current(nxSpiRising) && c.current(nxSpiRising) ? 0 : -EIO;
    }
    bool check() {
        result=armcpu_nx_pdc_guard(nxWatchdogIrq,locked,this);
        return !result;
    }
    const char *reason() const {
        switch (result) {
            case -101: return "group";
            case -102: return "enabled";
            case -103: return "pending";
            case -104: return "active";
            case -EBUSY: return "changed";
            default: return "route";
        }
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
    const unsigned spi=__atomic_load_n(&nxSpiTrial,__ATOMIC_ACQUIRE);
    if (spi==3 || !mapping.open(NxDirectMap::Observe) || !mapping.sample(x,spi==2)) return nxDirectReject();
    const auto &old=nxPinPrevious;
    const int delta=!old.activity.valid ? 0 : !old.sameRoute(x) ? -1 :
                    nx_adsp_activity_compare(&old.activity,&x.activity);
    const unsigned trial=__atomic_load_n(&nxPinTrial,__ATOMIC_ACQUIRE);
    if (delta || x.slave || x.cfg!=(trial==2?6u:4u) || trial==3) nxPinVeto=true;
    char status[96]={};
    if (trial==2) {
        NxSpiCheck probe{mapping,x,false};
        x.guarded=!nxPinVeto && !nxParentBank && probe.check() && nxDirectHeld();
        const char *block=nxPinVeto?"veto":nxParentBank?"bank":!x.guarded?probe.reason():
                          !x.layout()?"layout":"none";
        if (!x.guarded) nxPinVeto=true;
        const int bytes=snprintf(status,sizeof status,
            " spi486=%s layout=%u bank_idle=%u guard=%u missing=%u block=%s",
            spi==2?"edge":"ones",unsigned(x.layout()),unsigned(!nxParentBank),unsigned(x.guarded),x.missing(),block);
        if (bytes<=0 || unsigned(bytes)>=sizeof status) return nxDirectReject(-EOVERFLOW);
    }
    const int n=snprintf(text,size,
        "PDC6 masked=1 type_bits=%u enable_bit=0 wdog=71 spis=%u gpios=%u direct=%u "
        "spi_ones=%u/7 smem=%u change=%d slave=%s veto=%u%s applied=0",
        x.cfg,x.spis(),x.gpios(),unsigned(x.direct()),x.ones(),x.activity.present,
        delta<0 ? -1 : delta,!x.input ? "absent" : x.slave ? "busy" : "zero",unsigned(nxPinVeto),status);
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
    if (!mapping.open(NxDirectMap::Pin)) return nxDirectReject();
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

// Explicit second-window experiment only after a new, post-pin sample.
// Remain in online state 4, including after successful readback.
extern "C" int nx_pdc_spi(int request) {
    if (!request) return int(__atomic_load_n(&nxSpiTrial,__ATOMIC_ACQUIRE));
    if (request!=1) return -EINVAL;
    NxAuditLease guard;
    if (!guard.acquired || !nxDirectReady() || !nx_online::allowed()) return -EBUSY;
    if (__atomic_load_n(&nxSpiTrial,__ATOMIC_ACQUIRE)) return -EALREADY;
    const auto &old=nxPinPrevious;
    if (__atomic_load_n(&nxPinTrial,__ATOMIC_ACQUIRE)!=2 || nxPinVeto || nxParentBank ||
        !old.guarded || !old.activity.valid || old.slave || old.cfg!=6 ||
        old.words[2]!=UINT32_MAX || !old.layout()) return -ENOTSUP;
    const uint64_t now=nxBatteryClock();
    if (now<old.ms || now-old.ms<500 || now-old.ms>30000) return -EAGAIN;
    __atomic_store_n(&nxSpiTrial,1u,__ATOMIC_RELEASE);
    auto fail=[](bool written) {
        __atomic_store_n(&nxSpiTrial,written?3u:4u,__ATOMIC_RELEASE);
        return nxDirectReject(written?-EIO:-EBUSY);
    };
    NxDirectSample x{};
    auto unchanged=[&](const NxDirectMap &m) {
        return m.sample(x) && x.cfg==6 && !x.slave && x.sameRoute(old) &&
               !nx_adsp_activity_compare(&old.activity,&x.activity) && nxDirectHeld();
    };
    // Check again with read-only mappings before granting even temporary
    // write access. Release the old views before creating the new ones.
    {
        NxDirectMap check{};
        if (!check.open(NxDirectMap::Observe) || !unchanged(check)) return fail(false);
        NxSpiCheck preflight{check,old,false};
        if (!preflight.check()) return fail(false);
    }
    NxDirectMap mapping{};
    if (!mapping.open(NxDirectMap::Spi) || !unchanged(mapping)) return fail(false);
    NxSpiCheck action{mapping,old,true};
    if (!action.check() || !action.attempted) return fail(action.attempted);
    // Advance only the expected bit. A change in any other word, route,
    // peer state or trigger keeps the result uncertain until reboot.
    NxDirectSample expected=old;
    expected.words[2]=nxSpiRising;
    NxSpiCheck verify{mapping,expected,false};
    if (!mapping.sample(x,true) || x.cfg!=6 || x.slave || !x.sameRoute(expected) ||
        nx_adsp_activity_compare(&old.activity,&x.activity) || !verify.check() ||
        !nxDirectHeld()) return fail(true);
    nxPinPrevious=x;
    __atomic_store_n(&nxSpiTrial,2u,__ATOMIC_RELEASE);
    return 0;
}
