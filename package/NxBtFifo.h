// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J QUP2 SE6: one WCN7850 version query at the initial baud rate.
// This candidate has NO device backend. The eventual board owner, not
// this client, must establish and retain the clock, pin and radio leases.
// Register definitions: Linux v6.18.66 geni-se.h and qcom_geni_serial.c.
#pragma once
#include "NxBtFirmware.h"
#include "NxUartClock.h"

namespace nx_bt {
struct VersionLease {
    uint64_t generation=0;
    uint32_t base=0, wrapperVersion=0, interrupt=0;
    UartClock clock{};
    uint32_t pins[5]{}; // active CTS, RTS, TX, RX, BT_EN. Never touch 80 or 82.
    bool fifoExclusive=false, irqReservedMasked=false, dmaDetached=false;
    bool pinsHeld=false, radioReady=false, wlanHeld=false, clockHeld=false;
    bool valid() const {
        if (!generation || base!=0x898000 || interrupt!=493 || !clock.matchesInitial() ||
            wrapperVersion<0x20050000 || wrapperVersion>=0x40000000 || !fifoExclusive ||
            !irqReservedMasked || !dmaDetached || !pinsHeld || !radioReady ||
            !wlanHeld || !clockHeld) return false;
        constexpr uint32_t expected[]={4,5,7,4,0x3c0};
        for (unsigned i=0;i<5;++i) {
            // Both EGPIO bits together mean the pin has been handed back.
            // An unclaimed EGPIO, strong pull or other mode is not enough.
            if (pins[i]!=expected[i] && pins[i]!=(expected[i]|0x1800)) return false;
        }
        return true;
    }
};

struct VersionResult {
    enum Error { None, Denied, Busy, Unsupported, Timeout, LineError, BadReply, UnknownChip,
                 Revoked, Bus, Unresolved };
    Error error=Denied;
    bool changed=false, retired=false;
    NxBtVersion version{};
    bool matched() const { return error==None && retired && changed; }
    bool needsOwner() const { return changed && !retired; }
};

// The caller serializes the whole exchange on its own worker. IO.holds
// must revalidate the complete grant (including the radio and AP clock)
// and fence revocation against each read/write. IO accesses are ordered
// 32-bit words relative to UART14. No interrupt, DMA or wrapper writes.
template<class IO> class VersionProbe final {
    using R=VersionResult;
    enum : uint32_t {
        Status=0x40, MClock=0x48, SClock=0x4c, Disabled=0x64, Revision=0x68, Select=0x7c,
        Loop=0x22c, Granularity=0x254, Dma=0x258, TxCfg=0x25c, Tx0=0x260, Tx1=0x264,
        TxWord=0x268, Stop=0x26c, TxLen=0x270, RxCfg=0x280, Rx0=0x284, Rx1=0x288,
        RxWord=0x28c, Stale=0x294, TxParity=0x2a4, RxParity=0x2a8, Rfr=0x2ac,
        MCmd=0x600, MCtrl=0x604, MIrq=0x610, MEnable=0x614, MClear=0x618,
        SCmd=0x630, SCtrl=0x634, SIrq=0x640, SEnable=0x644, SClear=0x648,
        Tx=0x700, Rx=0x780, TxCount=0x800, RxCount=0x804, RxWm=0x810, RxRfr=0x814,
        Lines=0x908, Gsi=0xe18, Irq=0xe1c, Param0=0xe24, Param1=0xe28,
        Master=1, Secondary=1<<12, Start=1<<27, Cancel=4,
        Done=1, Cancelled=16, RxNotice=3u<<26, TxNotice=1u<<30,
        SecSummary=1u<<31, TxNotEmpty=1u<<21
    };
    IO &io;
    uint64_t key=0, start=0, last=0;
    unsigned depth=0, received=0;
    uint8_t response[21]{};
    bool used=false, lost=false, master=false, secondary=false, sized=false;
    R result{};

    bool hold() {
        if (lost) return false;
        if (io.holds(key)) return true;
        result.error=R::Revoked;
        lost=true;
        return false;
    }
    bool busError() { result.error=R::Bus; lost=true; return false; }
    bool read(unsigned reg,uint32_t &v) {
        if (!hold()) return false;
        if (!io.read(reg,v) || (v==UINT32_MAX && reg!=Rx)) return busError();
        return true;
    }
    bool is(unsigned reg,uint32_t expected) {
        uint32_t v=0;
        return read(reg,v) && v==expected;
    }
    bool write(unsigned reg,uint32_t v) {
        if (!hold()) return false;
        result.changed=true; // even a failed write might have reached the SE
        if (!io.write(reg,v)) return busError();
        io.fence();
        return hold();
    }
    bool before(uint64_t from,uint64_t span) {
        const auto t=io.nowUs();
        if (t<last || t<from || t-from>=span) return false;
        last=t;
        return true;
    }
    bool configured(uint32_t version) {
        uint32_t rev=0, disabled=0, tx=0, rx=0;
        if (!read(Revision,rev) || ((rev>>8)&255u)!=2 || !read(Disabled,disabled) || (disabled&1u) ||
            !read(Param0,tx) || !read(Param1,rx)) return false;
        const uint32_t mask=version>=0x300a0000 ? 255u : 63u;
        depth=(rx>>16)&mask;
        if (((tx>>24)&63u)!=32 || ((rx>>24)&63u)!=32 || ((tx>>16)&mask)<2 || depth<8) return false;
        // The owner has prepared 115200 8N1 x16, CTS respected, automatic
        // RFR and FIFO packing of four bytes per word, low byte first.
        constexpr unsigned fields[][2]={
            {Dma,0},{Gsi,0},{Irq,0},{MEnable,0},{SEnable,0},{Loop,0},{Select,0},
            {MClock,0x41},{SClock,0x41},{Granularity,0},{TxCfg,0},{RxCfg,0},
            {Tx0,0x4380e},{Tx1,0xc3e0e},{Rx0,0x4380e},{Rx1,0xc3e0e},
            {TxWord,8},{RxWord,8},{Stop,0},{TxParity,0},{RxParity,0},
            {Stale,160},{Rfr,0},{RxWm,2}
        };
        for (const auto &f:fields) if (!is(f[0],f[1])) return false;
        return is(RxRfr,depth-2);
    }
    bool linesReady() {
        uint32_t lines=0;
        return read(Lines,lines) && (lines&3u)==1; // RX high, CTS asserted low
    }
    bool idle() {
        uint32_t active=0;
        return read(Status,active) && !(active&(Master|Secondary)) && is(MIrq,0) && is(SIrq,0) &&
               is(TxCount,0) && is(RxCount,0) && is(TxLen,0) && linesReady();
    }
    bool drain(uint32_t status) {
        const unsigned words=status&0x1ffffffu, valid=(status>>28)&7u;
        const bool tail=(status>>31)!=0;
        if (!words) return status==0;
        if (words>depth || valid>4 || (!tail && valid) || (status&0x0e000000u)) return false;
        const unsigned n=(words-1)*4+(tail && valid?valid:4);
        if (n>sizeof response-received) return false;
        for (unsigned word=0,bytes=0;word<words;++word) {
            uint32_t v=0;
            if (!read(Rx,v)) return false;
            for (unsigned k=0;k<4 && bytes<n;++k,++bytes) response[received++]=uint8_t(v>>(k*8));
        }
        return true;
    }
    R::Error decode(NxBtVersion &version) {
        constexpr uint8_t header[]={4,0x0e,0x12,1,0,0xfc};
        static_assert(sizeof header+15==sizeof response);
        if (received!=sizeof response) return R::BadReply;
        for (unsigned i=0;i<sizeof header;++i) if (response[i]!=header[i]) return R::BadReply;
        if (nx_bt_version(response+sizeof header,15,&version)!=NxBtOk) return R::BadReply;
        NxBtFile file{};
        return nx_bt_select(&version,NxBtPatch,0,&file)==NxBtOk ? R::None : R::UnknownChip;
    }
    R::Error exchange(NxBtVersion &version) {
        if (!before(start,250000) || !write(SCmd,Start)) return R::Timeout;
        secondary=true;
        bool queued=false;
        uint64_t quiet=0;
        // A time limit as well as a poll bound, including a stalled clock.
        for (unsigned i=0;i<251 && before(start,250000);++i) {
            uint32_t state=0,m=0,s=0,rx=0;
            if (!read(Status,state) || !read(MIrq,m) || !read(SIrq,s) || !read(RxCount,rx)) return R::Bus;
            if ((s&~RxNotice) || (m&~(Done|TxNotice|TxNotEmpty|SecSummary|RxNotice))) return R::LineError;
            if (!master) {
                if ((state&Master) || m || s || rx || !is(TxCount,0)) return R::Busy;
                if (state&Secondary) {
                    if (!linesReady() || !is(TxLen,0)) return R::Busy;
                    if (!write(TxLen,5)) return R::Bus;
                    sized=true;
                    if (!is(TxLen,5) || !write(MCmd,Start)) return R::Bus;
                    master=true;
                }
            } else if (!(state&Secondary)) return R::LineError;
            else if (!queued) {
                if ((m&Done) || s || rx || !is(TxCount,0)) return R::Busy;
                if (state&Master) {
                    // H4 command 01 00 fc 01 19. TX_LEN discards padding.
                    if (!linesReady()) return R::Busy;
                    if (!write(Tx,0x01fc0001) || !write(Tx,0x19)) return R::Bus;
                    queued=true;
                }
            } else {
                if (!drain(rx)) return R::BadReply;
                if ((s&RxNotice) && !write(SClear,s&RxNotice)) return R::Bus;
                if ((m&RxNotice) && !write(MClear,m&RxNotice)) return R::Bus;
                if ((m&Done) && !(state&Master) && is(TxCount,0) && received==sizeof response) {
                    if (!quiet) quiet=last;
                    else if (last-quiet>=2000) return decode(version);
                } else quiet=0;
            }
            if (!hold()) return R::Revoked;
            io.waitOneMs();
        }
        return R::Timeout;
    }
    // Cancel only sequencers we started. Do not drain a foreign tail,
    // clear unrelated status, issue ABORT or reset the shared wrapper.
    bool retire() {
        const auto began=io.nowUs();
        uint32_t state=0;
        if (began<last || !read(Status,state)) return false;
        const bool stopM=master && (state&Master), stopS=secondary && (state&Secondary);
        if ((stopM && !write(MCtrl,Cancel)) || (stopS && !write(SCtrl,Cancel))) return false;
        for (unsigned i=0;i<11 && before(began,10000);++i) {
            uint32_t m=0,s=0;
            if (!read(Status,state) || !read(MIrq,m) || !read(SIrq,s)) return false;
            if ((state&(Master|Secondary)) || (stopM && !(m&Cancelled)) || (stopS && !(s&Cancelled))) {
                io.waitOneMs();
                continue;
            }
            // No receipt for the secondary command, or a command that
            // ended unexpectedly, must not qualify a controller.
            if (!stopS || (master && !stopM && !(m&Done))) return false;
            const unsigned expectedM=(master?(stopM?Cancelled:Done)|TxNotice:0u)|RxNotice;
            if ((m&~(expectedM|SecSummary)) || (s&~(Cancelled|RxNotice)) ||
                !is(TxCount,0) || !is(RxCount,0)) return false;
            if (s && !write(SClear,s)) return false;
            if ((m&expectedM) && !write(MClear,m&expectedM)) return false;
            if (sized && (!is(TxLen,5) || !write(TxLen,0))) return false;
            io.fence();
            return idle() && before(began,10000) && hold();
        }
        return false;
    }
public:
    explicit VersionProbe(IO &backend):io(backend) {}
    VersionProbe(const VersionProbe &)=delete;
    VersionProbe &operator=(const VersionProbe &)=delete;
    R run(const VersionLease &grant) {
        if (used) return result; // never repeat, even on a timeout
        used=true;
        if (!grant.valid()) return result;
        key=grant.generation;
        start=last=io.nowUs();
        NxBtVersion candidate{};
        R::Error err=R::Unsupported;
        if (configured(grant.wrapperVersion)) {
            io.fence();
            err=R::Busy;
            if (idle()) {
                io.fence();
                if (idle()) err=exchange(candidate);
            }
        }
        if (result.changed && !lost) result.retired=retire();
        if (lost) return result;
        if (result.needsOwner()) err=R::Unresolved;
        result.error=err;
        if (result.matched()) result.version=candidate;
        return result;
    }
};
} // namespace nx_bt
