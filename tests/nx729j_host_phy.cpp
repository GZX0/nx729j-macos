// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxHostPhy.h"
#include <assert.h>

namespace {
using namespace nx_usb::hostphy;
constexpr uint64_t ticket=0x200000003ull;
constexpr unsigned bcr=0x112000, dwc=0xa60c000, core=0xa600000;
constexpr unsigned qs=0xa6f8800, phy=0x88e3000;
constexpr unsigned postdiv=0x13905c;
struct Bus {
    struct Word { unsigned pa,v; };
    Word words[80]={
        {0x139008,0x10000}, {0x15001c,0x10000},
        {0x139000,0}, {bcr,0}, {0x150000,0}, {0x150008,0},
        {0x139018,1}, {0x139088,1}, {0x13908c,1}, {0x139028,1}, {0x139024,1},
        {0x139060,1}, {0x139064,1}, {0x139068,1}, {0x13906c,0},
        {0x1fd5108,1}, {0x1fd5118,1}, {0x13902c,0}, {0x139030,0x105}, {0x139044,0}, {0x139048,0},
        {postdiv,0},
        {dwc+0x120,0x33313130}, {dwc+0x110,0x102001}, {dwc+0x140,0x4020400a},
        {dwc+0x14c,0x10420086}, {dwc+0x704,0xf00000}, {dwc+0x70c,0xd24a74},
        {dwc+0x118,0x7e800000}, {dwc+0x40c,0}, {dwc+0x200,0x140}, {dwc+0x1a0,0x3138302a},
        {qs+8,4}, {qs+0x10,0x10000000}, {qs+0x30,0},
        {core,0x01100040}, {core+0x40,0}, {core+0x44,1},
        {phy+0x3c,0}, {phy+0x50,0}, {phy+0x54,0}, {phy+0x58,0}, {phy+0x5c,0},
        {phy+0x60,0}, {phy+0x64,0}, {phy+0x68,0}, {phy+0x6c,0x20}, {phy+0x70,0},
        {phy+0x78,0}, {phy+0x7c,0}, {phy+0x94,0}, {phy+0x98,0}, {phy+0xb8,0}, {phy+0x130,0}
    };
    unsigned &reg(uint64_t pa) {
        for (auto &w:words) if (w.pa==pa) return w.v;
        assert(false);
        return words[0].v;
    }
    uint8_t pm[256]{};
    bool host=false, skipRole=false, revoked=false, noPower=false;
    uint32_t status=0x402b0000, flip=0, change=0, contacts=0;
    unsigned writes=0, reads=0, fault=0, drop=0, failedRead=0, guards=0, lose=0;
    unsigned elapsed=0, slow=0, controls=0, gcc=0, resets=0;
    unsigned postReads=0, changePostAt=0;
    unsigned settle=0, polls=0, cmds=0, notReady=0, busyStatus=0x800, cnrAgain=0, capReads=0;
    unsigned cnrSleep=0, extraDelay=0, capChanges=0;
    enum Interrupt { None, DropPower, NewCable, ClockLost, Cancel, NewRole } interrupt=None;
    bool cnr=false;
    uint32_t portGeneration=17;
    bool pending=false, foreign=false;
    explicit Bus(bool vendor=false) {
        pm[4]=11; pm[5]=14; pm[8]=0x80; pm[0x46]=0x80;
        pm[0x51]=vendor?10:8; pm[0x54]=3; pm[0x57]=vendor?4:5;
    }
    bool phyHeld(uint64_t gen) {
        assert(!revoked);
        if (++guards==lose) revoked=true;
        return !revoked && gen==ticket;
    }
    bool powerHeld(uint64_t gen) { assert(!revoked); return gen==ticket && !noPower; }
    uint64_t nowMs() const { return 5000+elapsed/1000; }
    void delayUs(unsigned t) {
        assert(!revoked);
        if (t==100000) { assert((reg(dwc+0x110)&0x3800)==0x2800); ++resets; }
        if (t==150) assert(reg(bcr)==1);
        if (t==20000) {assert(host && !settle && !polls); ++settle;}
        if (t==10000 && host) {
            assert(cnr && !cmds && polls && settle==1);
            ++cnrSleep;
            elapsed+=extraDelay;
            if (interrupt==DropPower) noPower=true;
            if (interrupt==NewCable) ++portGeneration;
            if (interrupt==ClockLost) reg(postdiv)=1;
            if (interrupt==Cancel) lose=guards+1;
            if (interrupt==NewRole) reg(dwc+0x118)=0;
        }
        elapsed+=t+slow;
    }
    bool evidence(nx_host_path::Evidence &e,uint64_t &time) {
        assert(!revoked);
        using Pan=nx_host_path::Pan;
        time=nowMs();
        e.pan={Pan::Listening,Pan::None,0,0,false};
        e.alt.listening=true;
        e.port={nx_ucsi::View::Ready,portGeneration,status,0x110,0,4990};
        e.pending=pending;
        if (foreign) e.alt.events=1;
        return true;
    }
    bool contact(nx_port_live::Status &cc) {
        assert(!revoked);
        if (++contacts==change) ++portGeneration;
        nx_usb::Sense sample{2,0x5147,0x2ae,2,2,0x19,0xa9u|(flip<<1)};
        cc=nx_port_live::connectedSample([&](uint32_t *g,uint32_t *s){
            *g=portGeneration; *s=status; return true;
        },[&](){
            return nx_port_live::withDirection([&](unsigned off){return off?flip:1u;},
                [&](){return nx_port_live::decode(sample);});
        },false);
        return true;
    }
    bool readPhysical(uint64_t pa,uint32_t &v) {
        assert(!revoked && !(pa&3));
        if (host) assert(pa!=dwc+0x704 && pa!=dwc+0x70c);
        if (pa>=core && pa<dwc) assert(host && !skipRole && settle==1);
        if (++reads==failedRead) return false;
        v=reg(pa);
        if (pa==core && ++capReads==capChanges) v=0x01100060;
        if (pa==core+0x44) {
            ++polls;
            if (polls<=notReady || polls==cnrAgain) v=busyStatus;
            cnr=(v&0x800)!=0;
        }
        if (pa==core+0x40) {assert(!cnr && polls); ++cmds;}
        if (pa==postdiv && ++postReads==changePostAt) v|=1;
        return true;
    }
    bool updateGcc(uint64_t pa,uint32_t clear,uint32_t set) {
        assert(!revoked && pa==bcr && clear+set==1 && gcc<2 && set==1-gcc);
        assert(pm[0xe8]==0x40 && pm[0xed]==0x40);
        ++gcc;
        if (++writes!=drop) reg(pa)=(reg(pa)&~clear)|set;
        return writes!=fault;
    }
    bool writeHost(uint64_t pa,uint32_t v) {
        assert(!revoked && gcc==2 && !reg(bcr));
        if (++writes==drop) return true;
        if (pa>=phy && pa<=phy+0x130) {
            assert(!host && !controls);
            if (pa==phy+0x64) assert(!(v&1));
        } else if (pa==qs+8) {
            const unsigned steps[]={0x104,0x10d,0xd};
            assert(!host && controls<3 && v==steps[controls]);
            ++controls;
        } else if (pa==qs+0x10) assert(!host && !v && controls==3);
        else if (pa==dwc+0x110) {
            assert(!host && !(v&~0x103801u) && !(reg(qs+0x10)));
            host=(v&0x3800)==0x1000;
            if (host) assert(!(reg(dwc+0x200)&0x140));
            if (host && !skipRole) reg(dwc+0x118)|=1;
        } else assert(pa==dwc+0x200 && !v && !host && controls==3);
        reg(pa)=v;
        return writes!=fault;
    }
    bool readRepeater(uint8_t index,uint8_t &v) {
        assert(!revoked && !gcc);
        if (++reads==failedRead) return false;
        v=pm[index]; return true;
    }
    bool writeRepeater(uint8_t index,uint8_t v) {
        assert(!revoked && !gcc);
        assert((index==0xe8 || index==0xed) && v==0x40);
        if (++writes!=drop) pm[index]=v;
        return writes!=fault;
    }
    Report run() {return prepare(*this,ticket);}
};
void valid() {
    // Replay both observed DSTS values. Clock roots and revisions were
    // not part of those captures, so test the Linux choices separately.
    constexpr unsigned roots[]={0x104,0x105,0x108,0x608};
    constexpr unsigned revisions[]={0x3131302a,0x3132302a,0x3136302a,0x3137302a,
                                    0x3138302a,0x3139302a,0x3230302a};
    for (unsigned vendor=0;vendor<2;++vendor) for (unsigned cc=0;cc<2;++cc)
    for (auto root:roots) for (auto version:revisions) {
        Bus b(vendor);
        b.flip=cc;
        if (cc) b.status=0x802b0000;
        if (vendor) b.reg(dwc+0x70c)=0xd2b8b4;
        b.reg(dwc+0x1a0)=version;
        b.reg(0x139030)=root;
        b.reg(0x139048)=cc;
        Transition<Bus> audit(b,ticket);
        const auto pre=audit.audit();
        assert(pre.stage==Clocks && !pre.ready() && !pre.error && !pre.touched && !b.writes);
        assert(!audit.run().ready() && !b.writes && !b.host);
        Transition<Bus> t(b,ticket);
        const auto r=t.run();
        assert(r.ready() && r.touched && r.writes==b.writes && !r.repeater && b.host);
        assert(b.reg(dwc+0x110)==0x101001 && b.reg(phy+0x6c)==0x70 &&
               b.reg(phy+0x54)==0x4b && b.reg(phy+0x64)==0x14 && b.reg(phy+0x5c)==0xc8);
        assert(b.resets==unsigned(version<0x3139302a) && b.pm[0x51]==(vendor?10:8) && b.pm[0x57]==(vendor?4:5));
        assert(!t.run().ready() && b.writes==r.writes);
    }
}
void inheritedUtmi() {
    using Clock=nx_usb::detail::DisplayClock;
    for (unsigned scenario=0;scenario<64;++scenario) {
        Bus b;
        const unsigned mux=scenario&3u, off=(scenario>>2)&1u, on=(scenario>>3)&1u;
        const unsigned scratch=scenario>>4;
        b.reg(0x13906c)=mux;
        b.reg(0x139068)=on|(off<<31);
        const unsigned options[]={4,13,0x10d,0x105};
        b.reg(qs+8)=options[scratch];
        unsigned coreReads=0;
        auto get=[&](uint64_t pa,uint32_t &value) {
            if (pa>=dwc && pa<dwc+0x800) ++coreReads;
            value=b.reg(pa);
            return true;
        };
        const bool pipe=!mux && !off && on;
        const bool utmi=scratch==1 && (mux==0 || mux==2) && off!=on;
        const bool normal=pipe && !scratch;
        const auto ordinary=nx_usb::sample(get);
        assert((ordinary.state==nx_usb::Halted)==pipe);
        coreReads=0;
        Clock detected{};
        const auto s=nx_usb::sample(get,nullptr,&detected);
        assert((s.state==nx_usb::Halted)==(utmi || normal));
        assert(detected.independent()==utmi);
        if (!utmi && !normal) assert(!coreReads);
        if (utmi) {
            const auto original=detected;
            b.reg(0x13906c)^=2;coreReads=0;
            assert(nx_usb::sample(get,nullptr,&detected).state!=nx_usb::Halted && !coreReads);
            b.reg(0x13906c)^=2;
            constexpr unsigned changes[]={0x139044u,0x139048u,0x13905cu,0x139000u,0x139060u,
                              0x139064u,0x1fd5108u,0x1fd5118u,0x150000u,0x150008u};
            for (auto change:changes) {
                b.reg(change)^=change==0x139048?256:1;
                assert(nx_usb::sample(get,nullptr,&detected).state!=nx_usb::Halted && !coreReads);
                b.reg(change)^=change==0x139048?256:1;
            }
            assert(detected.agrees(original));
            unsigned reads=0;
            auto changed=[&](uint64_t pa,uint32_t &value) {
                get(pa,value);
                if (pa==qs+8 && ++reads==3) value=4;
                return true;
            };
            assert(nx_usb::sample(changed,nullptr,&detected).state!=nx_usb::Halted && !coreReads);
        }
        assert(!b.writes);
    }
}
void divider() {
    // Only bits [3:0] select the ratio. HID encodings 0 and 1 both
    // pass the XO through, but post-divider encoding 1 halves the rate.
    Bus ref;
    ref.reg(postdiv)=0xa5000010;
    assert(ref.run().ready() && ref.postReads>=4 && !(ref.postReads&1));
    for (unsigned div=1;div<=15;++div) {
        Bus b;
        b.reg(postdiv)=div;
        const auto r=Transition<Bus>(b,ticket).audit();
        assert(r.stage==Clocks && r.error==Power && r.pa==postdiv && r.value==div);
        assert(!r.touched && !b.writes && b.postReads==1);
    }
    for (unsigned at=1;at<=ref.postReads;++at) {
        Bus b;
        b.changePostAt=at;
        const auto r=b.run();
        assert(r.error==(at==1 ? Power : Stale) && r.pa==postdiv && r.value==1);
        assert(!r.ready() && b.postReads==at && r.touched==(at>2));
        if (at<=2) assert(!b.writes && !b.host);
    }
    Bus failed;
    failed.reg(postdiv)=UINT32_MAX;
    assert(failed.run().error==Access && !failed.writes);
}
void blocked() {
    Bus raw;
    assert(!prepare(raw,0).ready() && !prepare(raw,ticket+1).ready() && !raw.reads && !raw.writes);
    constexpr uint32_t rejected[]={0x202b0000u,0x402b5a44u,0x403b0000u,0x40290000u,0x406b0000u};
    for (const auto word:rejected) {
        Bus b; b.status=word;
        assert(!b.run().ready() && !b.reads && !b.writes);
    }
    const Bus::Word bad[]={
        {0x139008,0}, {0x1fd5118,0}, {0x139048,3}, {0x139030,0x106}, {0x13902c,1},
        {dwc+0x110,0x1000}, {dwc+0x704,1u<<31}, {dwc+0x70c,0}, {dwc+0x1a0,0},
        {dwc+0x40c,4}, {dwc+0x40c,1u<<31}, {dwc+0x118,0x10}, {dwc+0x140,1}, {dwc+0x200,1u<<17},
        {qs+0x10,0x10100000}, {qs+8,13}, {qs+0x30,1u<<24}
    };
    for (auto w:bad) {
        Bus b; b.reg(w.pa)=w.v;
        assert(!b.run().ready() && !b.writes);
    }
    Bus a; a.noPower=true; assert(a.run().error==Power && !a.reads);
    Bus p; p.pending=true; assert(!p.run().ready() && !p.reads);
    Bus q; q.foreign=true; assert(!q.run().ready() && !q.reads);
    Bus c; c.skipRole=true; assert(c.run().error==Timeout);
    Bus d; d.slow=1000000; assert(d.run().error==Stale && !d.host);
    Bus f; f.pm[4]=10; assert(f.run().error==RepeaterError && !f.writes);
    Bus g; g.pm[8]=0; assert(g.run().repeater==nx_eusb2::Timeout && !g.writes);
    Bus k; k.pm[0x46]=0; assert(k.run().repeater==nx_eusb2::Configuration && !k.writes);
    Bus h; h.reg(core+0x40)=1; assert(h.run().error==Verify);
    Bus i; i.reg(core+0x44)=0; assert(i.run().error==Busy);
    Bus j; j.reg(phy+0x64)=1; assert(j.run().error==Verify && !j.host);
}
void controllerReady() {
    Bus ref;
    assert(ref.run().ready() && ref.settle==1 && !ref.cnrSleep && ref.cmds==2 && ref.polls==4);
    for (unsigned polls=1;polls<=19;++polls) {
        for (unsigned halted=0;halted<=1;++halted) {
            Bus b;
            b.notReady=polls;
            b.busyStatus=0x818|halted; // event and port bits are not faults
            auto r=b.run();
            assert(r.ready() && b.cmds==2 && b.polls==polls+4 && b.cnrSleep==polls);
            assert(b.writes==ref.writes && b.elapsed==ref.elapsed+polls*10000);
        }
    }
    Bus never;
    never.notReady=20;
    const auto timeout=never.run();
    assert(timeout.stage==Controller && timeout.error==Timeout && timeout.pa==core+0x44);
    assert(!never.cmds && never.polls==20 && never.cnrSleep==19 && never.writes==ref.writes);
    Bus late;
    late.notReady=1; late.extraDelay=190000;
    assert(late.run().error==Timeout && late.polls==1 && !late.cmds);
    Bus expired;
    expired.notReady=1; expired.extraDelay=1000000;
    assert(expired.run().error==Stale && expired.polls==1 && !expired.cmds);
    constexpr unsigned errors[]={4,0x100,0x200,0x400,0x1000};
    for (unsigned bits:errors) {
        Bus b;
        b.notReady=1; b.busyStatus=0x801|bits;
        assert(b.run().error==Busy && !b.cmds && !b.cnrSleep);
    }
    constexpr Bus::Interrupt cases[]={Bus::DropPower,Bus::NewCable,Bus::ClockLost,Bus::Cancel,Bus::NewRole};
    for (auto stop:cases) {
        Bus b;
        b.notReady=1; b.interrupt=stop;
        auto r=b.run();
        assert(r.stage==Controller && r.error && r.touched && b.polls==1 && !b.cmds);
        assert(b.cnrSleep==1 && b.writes==ref.writes);
    }
    for (unsigned poll=2;poll<=4;++poll) {
        Bus b;
        b.cnrAgain=poll;
        const auto r=b.run();
        assert(!r.ready() && r.stage==Controller && !b.cnrSleep && b.polls==poll);
    }
    for (unsigned read=2;read<=4;++read) {
        Bus b;
        b.capChanges=read;
        assert(b.run().error==Verify && b.capReads==read && !b.cnrSleep);
    }
    Bus moving;
    moving.notReady=1; moving.reg(core+0x44)=0;
    assert(moving.run().error==Busy && !moving.cmds);
    Bus active;
    active.notReady=1; active.reg(core+0x40)=2;
    assert(active.run().error==Verify && active.cmds==1);
    Bus gone;
    gone.reg(core+0x44)=UINT32_MAX;
    assert(gone.run().error==Access && !gone.cmds && !gone.cnrSleep);
}
void revoke() {
    Bus ref(true);
    assert(ref.run().ready());
    for (unsigned i=1;i<=ref.reads;++i) {
        Bus b(true); b.failedRead=i;
        assert(!b.run().ready() && b.reads==i);
    }
    for (unsigned i=1;i<=ref.writes;++i) {
        Bus b(true); b.fault=i;
        auto r=b.run();
        assert(!r.ready() && r.touched && r.writes==i && b.writes==i);
    }
    for (unsigned i=1;i<=ref.guards;++i) {
        Bus b(true); b.lose=i;
        assert(b.run().error==Lease && b.revoked);
    }
    for (unsigned i=1;i<=ref.contacts;++i) {
        Bus b(true); b.change=i;
        assert(!b.run().ready() && b.contacts==i);
    }
    Bus x; x.drop=1; assert(x.run().error==RepeaterError);
    Bus y; y.drop=3; assert(y.run().error==Verify && y.writes==3);
}
}
int main() { inheritedUtmi(); valid(); divider(); blocked(); controllerReady(); revoke(); }
