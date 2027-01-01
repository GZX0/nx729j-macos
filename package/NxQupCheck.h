// SPDX-License-Identifier: BSD-2-Clause-Patent
// Requests 1..5 only survey controllers. Request 6 is the isolated
// UART echo. Explicit accessory requests use the same clocked checks
// before the fixed-address reader is allowed to access the FIFO.
#pragma once
#include "NxQupClock.h"
namespace nx_qup {
template <class IO> class Check {
    using R=Report;
    IO &io;
    const Port &p;
    R &r;
    Clock<IO> owner;
    bool clean=true, stopped=false;
    enum : unsigned {
        Status=0x40, MClock=0x48, SClock=0x4c, Disable=0x64, Rev=0x68, Sel=0x7c,
        Loop=0x22c, Gran=0x254, Dma=0x258, TxCfg=0x25c, Tx0=0x260, Tx1=0x264,
        TxWord=0x268, Stop=0x26c, TxLen=0x270, RxCfg=0x280, Rx0=0x284, Rx1=0x288,
        RxWord=0x28c, Stale=0x294, TxParity=0x2a4, RxParity=0x2a8, Rfr=0x2ac,
        MCmd=0x600, MCtrl=0x604, MIrq=0x610, MEnable=0x614, MClear=0x618,
        SCmd=0x630, SCtrl=0x634, SIrq=0x640, SEnable=0x644, SClear=0x648,
        Tx=0x700, Rx=0x780, TxCount=0x800, RxCount=0x804, TxWm=0x80c, RxWm=0x810, RxRfr=0x814,
        Gsi=0xe18, Irq=0xe1c, P0=0xe24, P1=0xe28,
        M=1, S=1<<12, Start=1<<27, Cancel=4, Done=1, Cancelled=16,
        RxNotice=3u<<26, TxNotice=1u<<30, Summary=1u<<31, TxNotEmpty=1u<<21
    };
    bool fail(R::Error e) { return r.fail(e); }
    bool read(unsigned reg,unsigned &v) {
        if (stopped || !owner.holds() || !io.read(reg,v) || v==UINT32_MAX) {
            stopped=true;
            return fail(R::Revoked);
        }
        return true;
    }
    bool is(unsigned reg,unsigned expected) {
        unsigned v=0;
        return read(reg,v) && v==expected;
    }
    bool write(unsigned reg,unsigned v) {
        if (stopped || !p.uart() || r.request!=loop || !owner.holds()) {
            stopped=true;
            return fail(R::Revoked);
        }
        ++r.writes;
        if (!io.write(reg,v)) { stopped=true; return fail(R::Revoked); }
        io.fence();
        return true;
    }
    bool inspect() {
        r.step=R::Wrapper;
        // From here until both passes are complete we have no proof
        // that the clock is safe to drop.
        clean=false;
        if (!owner.holds()) return fail(R::Revoked);
        if (!io.connect(p,r.request>=loop)) return fail(R::Mapping);
        const unsigned version=io.wrapper();
        if (version<0x20050000 || version>=0x40000000) return fail(R::Unsupported);
        r.version=version;
        r.step=R::Engine;
        // SM8550 I2C master hub is FIFO only. The Linux master-hub
        // descriptor supplies TX=16 because HW_PARAM_0 is absent.
        // Do not infer a receive depth, consult IF_DISABLE or read
        // private DMA/geometry registers on these RTL engines.
        enum Index : unsigned { Firmware, State, Master, Slave, Out, In, Mode, Event, Global,
                                MMask, SMask, HubEnd, TxGeometry=HubEnd, RxGeometry,
                                Interface, TxDma, TxDmaIrq, RxDma, RxDmaIrq, Gpi, End };
        constexpr unsigned fields[]={Rev,Status,MIrq,SIrq,TxCount,RxCount,Dma,Gsi,Irq,MEnable,SEnable,
                                     P0,P1,Disable,0xc40,0xc48,0xd40,0xd48,0x2004};
        static_assert(sizeof fields/sizeof *fields==End);
        const unsigned n=p.hub()?HubEnd:End;
        unsigned data[End]{};
        for (unsigned i=0;i<n;++i) if (!read(fields[i],data[i])) return false;
        io.fence();
        for (unsigned i=n;i;--i) if (!is(fields[i-1],data[i-1])) return fail(R::Unstable);
        if (!owner.holds() || io.wrapper()!=version || !owner.holds()) return fail(R::Unstable);
        r.firmware=data[Firmware];
        r.protocol=(r.firmware>>8)&255;
        r.revision=data[Firmware]&255;
        const unsigned mask=version<0x300a0000?63:255;
        r.tx=p.hub()?16u:(data[TxGeometry]>>16)&mask;
        r.rx=p.hub()?0u:(data[RxGeometry]>>16)&mask;
        r.activity=(data[State]&(M|S)) | (data[Master]?2:0) | (data[Slave]?4:0) |
                   (data[Out]?8:0) | (data[In]?16:0);
        r.dma=(data[Mode]?1:0)|(data[Event]?2:0)|(data[TxDma]||data[RxDma]?4:0)|
              (data[TxDmaIrq]||data[RxDmaIrq]?8:0)|(data[Gpi]&1?16:0);
        r.irq=(data[Global]?1:0)|(data[MMask]?2:0)|(data[SMask]?4:0);
        if (r.activity) return fail(R::Active);
        if (r.dma) return fail(R::Dma);
        if (r.irq) return fail(R::Busy);
        clean=true;
        if (r.protocol!=(p.uart()?2u:3u)) return fail(R::Unsupported);
        if (!p.hub() && ((data[Interface]&1) || ((data[TxGeometry]>>24)&63)!=32 ||
            ((data[RxGeometry]>>24)&63)!=32 || r.tx<2 || r.rx<(p.uart()?8u:2u)))
            return fail(R::Unsupported);
        return true;
    }
    bool idle() {
        unsigned status=0;
        return read(Status,status) && !(status&(M|S)) && is(MIrq,0) && is(SIrq,0) &&
               is(TxCount,0) && is(RxCount,0) && is(TxLen,0) && is(Dma,0) && is(Gsi,0) &&
               is(Irq,0) && is(MEnable,0) && is(SEnable,0);
    }
    bool within(uint64_t start,uint64_t &last) {
        const uint64_t now=io.nowUs();
        if (now<last || now-start>=15000) return false;
        last=now;
        return true;
    }
    bool retire(bool master,bool secondary,bool sized) {
        if (!secondary) return !master && !sized && idle();
        unsigned status;
        if (!read(Status,status) || !(status&S) || (!master && (status&M))) return false;
        const bool cancel=master && (status&M);
        if ((cancel && !write(MCtrl,Cancel)) || !write(SCtrl,Cancel)) return false;
        for (unsigned i=0;i<120;++i) {
            unsigned m,s;
            if (!read(Status,status) || !read(MIrq,m) || !read(SIrq,s)) return false;
            if (!(status&(M|S)) && (s&Cancelled) && (!cancel || (m&Cancelled))) {
                const unsigned allowed=(master?((cancel?Cancelled:Done)|TxNotice):0u)|RxNotice;
                if ((m&~(allowed|Summary)) || (s&~(Cancelled|RxNotice)) ||
                    (master && !cancel && !(m&Done)) || !is(TxCount,0) || !is(RxCount,0)) return false;
                if (!write(SClear,s) || ((m&allowed) && !write(MClear,m&allowed))) return false;
                if (sized && (!is(TxLen,8) || !write(TxLen,0))) return false;
                return idle();
            }
            io.delay(10);
        }
        return false;
    }
    bool exchange(bool &master,bool &secondary,bool &sized) {
        constexpr unsigned data[]={0x49a5c36d,0x702cb196};
        const uint64_t start=io.nowUs();
        uint64_t last=start;
        if (!write(SCmd,Start)) return false;
        secondary=true;
        unsigned tx=0, rx=0;
        bool mismatch=false;
        for (unsigned i=0;i<320 && within(start,last);++i) {
            unsigned status,m,s,words;
            if (!read(Status,status) || !read(MIrq,m) || !read(SIrq,s) || !read(RxCount,words)) return false;
            if ((s&~RxNotice) || (m&~(Done|TxNotice|TxNotEmpty|Summary|RxNotice)))
                return fail(R::Rejected);
            if (!master) {
                if (m || s || words || (status&M) || !is(TxCount,0)) return fail(R::Active);
                if (status&S) {
                    if (!is(Loop,1) || !is(TxLen,0) || !write(TxLen,8)) return fail(R::Unstable);
                    sized=true;
                    if (!is(TxLen,8) || !write(MCmd,Start)) return fail(R::Unstable);
                    master=true;
                }
            } else if (!(status&S)) return fail(R::Rejected);
            else if (!tx) {
                if (words || s || (m&Done) || !is(TxCount,0)) return fail(R::Active);
                if (status&M) {
                    for (unsigned v:data) { if (!write(Tx,v)) return false; ++tx; }
                }
            } else {
                const unsigned n=words&0x1ffffffu;
                if (n>2-rx || (words&0x0e000000u) ||
                    ((words>>28)&7u && (words>>28)!=12u)) return fail(R::Bytes);
                for (unsigned j=0;j<n;++j) {
                    unsigned word=0;
                    if (!read(Rx,word)) return false;
                    mismatch|=word!=data[rx++];
                }
                if ((s&RxNotice) && !write(SClear,s&RxNotice)) return false;
                if ((m&RxNotice) && !write(MClear,m&RxNotice)) return false;
                if ((m&Done) && !(status&M) && rx==2 && is(TxCount,0)) {
                    if (mismatch) return fail(R::Bytes);
                    if (!within(start,last)) return fail(R::Expired);
                    r.echoed=8;
                    return true;
                }
            }
            io.delay(15);
        }
        return fail(R::Expired);
    }
    bool local() {
        r.step=R::Local;
        if (!idle() || !is(Loop,0)) return fail(R::Busy);
        // Run both disconnected sequencers at the same clock. The TCXO
        // case is an internal 120000-symbol/s check, not a WCN baud rate.
        const unsigned serial=r.hz==19200000?0xa1:0x41;
        const unsigned config[][2]={{Loop,1},{Sel,0},{Gran,0},{TxCfg,2},{RxCfg,0},{Tx0,0x4380e},
           {Tx1,0xc3e0e},{Rx0,0x4380e},{Rx1,0xc3e0e},{TxWord,8},{RxWord,8},{Stop,0},
           {TxParity,0},{RxParity,0},{Stale,160},{Rfr,0},{TxWm,0},{RxWm,2},{RxRfr,r.rx-2},
           {MClock,serial},{SClock,serial}};
        constexpr unsigned n=sizeof config/sizeof *config;
        unsigned before[n]{};
        for (unsigned i=0;i<n;++i) if (!read(config[i][0],before[i])) return false;
        if (before[0] || !idle()) return fail(R::Busy);
        clean=false;
        for (unsigned i=0;i<n;++i) {
            const unsigned reg=config[i][0], value=config[i][1];
            if (!is(reg,before[i]) || (value!=before[i] && (!write(reg,value) || !is(reg,value))))
                return fail(R::Unstable);
        }
        if (!idle()) return fail(R::Unstable);
        bool master=false,secondary=false,sized=false;
        const bool ok=exchange(master,secondary,sized);
        if (stopped || !retire(master,secondary,sized)) return fail(R::Quarantine);
        for (unsigned i=n;i;--i) {
            const unsigned reg=config[i-1][0], value=config[i-1][1];
            if (!is(reg,value) || (value!=before[i-1] && (!write(reg,before[i-1]) || !is(reg,before[i-1]))))
                return fail(R::Unstable);
        }
        if (!idle() || !is(Loop,0)) return fail(R::Unstable);
        clean=true;
        return ok;
    }
public:
    Check(IO &hw,const Port &port,R &report):io(hw),p(port),r(report),owner(hw,port,report) {}
    template<class Reader> void device(Reader &reader) {
        if (r.request<=loop || p.uart()) { r.fail(R::Denied); return; }
        if (owner.start() && inspect()) reader.run(owner,clean);
        owner.finish(clean && !stopped);
        if (!r.ok()) r.device.chip=r.device.state=0;
    }
    void run() {
        if (owner.start() && inspect() && r.request==loop) (void)local();
        owner.finish(clean && !stopped);
    }
};
template <class IO> Report execute(IO &io,unsigned request) {
    Report r{};
    r.request=request;
    if (!request || request>loop) { r.fail(Report::Denied); return r; }
    Check<IO> check(io,ports[request==loop?0:request-1],r);
    check.run();
    return r;
}
} // namespace nx_qup
