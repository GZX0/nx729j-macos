// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxDpUsbEvidence.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nx_dp_usb;
using nx_host_path::Evidence;
using Port=nx_ucsi::View;
using Pan=nx_alt::Subscription;
constexpr uint64_t now=50000;

void notify(Evidence &e,unsigned pin,unsigned flip,unsigned hpd,unsigned irq,uint64_t t) {
    uint8_t packet[32]={12,128,0,0,2,0,0,0,0x16,0,1,255};
    packet[13]=uint8_t(flip);
    packet[14]=pin&1 ? 2 : 3;
    packet[20]=uint8_t(pin|(hpd<<6)|(irq<<7));
    assert(e.alt.observe(packet,sizeof packet,t));
    ++e.pan.notices;
    ++e.pan.confirmed;
}
struct Fixture {
    Evidence e{};
    nx_port_live::Status cc{};
    Fixture(unsigned pin=3,unsigned flip=0,unsigned high=1,bool data=true,unsigned peer=2) {
        e.pan.state=Pan::Listening;
        e.alt.listening=true;
        notify(e,pin,flip,high,0,now-300);
        const uint32_t status=(peer<<29)|0x004b0000u|(data?0x00200000u:0);
        e.port={Port::Ready,7,status,0x110,0,now-160};
        e.port.events={true,true,1,2,2,status|0x5a44,6,0,2,2};
        e.port.contract={7,0x12340000,2};
        const nx_usb::Sense raw{2,0x5147,0x02ae,2,8,0x39,0xa9u|(flip<<1)};
        cc=nx_port_live::connectedSample([&](uint32_t *gen,uint32_t *word) {
            *gen=e.port.generation;
            *word=status;
            return true;
        },[&] {
            auto live=nx_port_live::decode(raw);
            live.pin11=int(flip);
            return live;
        },false);
    }
    Report get(uint64_t t=now) const { return inspect(e,cc,e,t); }
};
void unknown(Report r,Signal expected) {
    assert(r.signal==expected && r.pin==Pin::Unknown && r.usb2==Usb2::Unknown);
    assert(r.superSpeed()==SuperSpeed::Unknown && !r.generation && !r.event);
}
void matrix() {
    for (unsigned pin=3;pin<=4;++pin) for (unsigned flip=0;flip<2;++flip)
    for (unsigned high=0;high<2;++high) for (unsigned data=0;data<2;++data)
    for (unsigned peer=2;peer<=4;peer+=2) {
        Fixture f(pin,flip,high,data,peer);
        f.e.port.version=flip?0x120:0x110;
        const auto r=f.get();
        assert(r.signal==(high?Signal::HpdHigh:Signal::HpdLow));
        assert(r.generation==7 && r.event==1 && r.pin==(pin==3?Pin::C:Pin::D));
        assert(r.usb2==(data?Usb2::IndependentPair:Usb2::NotAdvertised));
        assert(r.superSpeed()==(pin==3?SuperSpeed::OccupiedByDp:SuperSpeed::SharedWithDp));
        char suffix[72]{};
        const int n=r.format(suffix,sizeof suffix,snprintf);
        assert(n>0 && unsigned(n)==strlen(suffix));
        assert(strstr(suffix,data ? " dp_dpair=independent " : " dp_dpair=unadvertised "));
        assert(nx_qmp::idlePoweredUsb2(f.e.alt,f.e.pan,f.e.port,now)==(!high && data && peer==2));
        f.cc.pin11^=1;
        unknown(f.get(),Signal::Contact);
    }
    unknown(Fixture(5).get(),Signal::Assignment);
    unknown(Fixture(6).get(),Signal::Assignment);
    unknown(Fixture(3,0,1,true,1).get(),Signal::Assignment);
    for (unsigned i=3;i<=6;++i) {
        Fixture f(i);
        assert(relevant(f.e.alt)==(i<=4));
        f.e.alt.mux=0;
        assert(!relevant(f.e.alt));  // Disconnect can retain the DP SVID.
    }
}
void edges() {
    Fixture f;
    auto a=f.e;
    notify(a,3,0,0,0,now-20);
    a.port.phase=Port::Expired;
    a.port.contract={}; a.port.status=0;
    unknown(inspect(f.e,f.cc,a,now),Signal::HpdTransition);
    unknown(inspect(a,f.cc,f.e,now),Signal::HpdTransition);
    auto pulse=f.e;
    notify(pulse,3,0,1,1,now-20);
    assert(pulse.alt.carryDpIrq(f.e.alt));
    unknown(inspect(f.e,f.cc,pulse,now),Signal::IrqActivity);
    unknown(inspect(pulse,f.cc,pulse,now),Signal::IrqActivity);
    auto end=pulse;
    notify(end,3,0,1,0,now-10);
    assert(end.alt.carryDpIrq(pulse.alt));
    unknown(inspect(end,f.cc,end,now),Signal::IrqActivity);
    assert(!nx_qmp::idlePoweredUsb2(end.alt,end.pan,end.port,now));
    auto bad=f.e;
    notify(bad,3,0,0,1,now-1);
    unknown(inspect(bad,f.cc,bad,now),Signal::PanInvalid);
    auto repeat=f.e;
    notify(repeat,3,0,1,0,now-1);
    unknown(inspect(f.e,f.cc,repeat,now),Signal::Changed);
    unknown(inspect(repeat,f.cc,repeat,now),Signal::Order);
    unknown(inspect(f.e,f.cc,Fixture(4).e,now),Signal::Changed);
}
void freshness() {
    Fixture f;
    assert(f.get(f.e.port.sampled+3999).signal==Signal::HpdHigh);
    unknown(f.get(f.e.port.sampled+4000),Signal::PortExpired);
    unknown(f.get(f.e.port.sampled-1),Signal::PortExpired);
    f.e.alt.received=now-29999;
    assert(f.get().signal==Signal::HpdHigh);
    unknown(f.get(now+1),Signal::PanExpired);
    f.e.alt.received=now+1;
    unknown(f.get(),Signal::PanExpired);
    f.e.alt.received=f.e.port.sampled;
    unknown(f.get(),Signal::Order);
}
void changes() {
    Fixture f;
    auto reject=[&](Evidence a,Signal reason) {
        unknown(inspect(f.e,f.cc,a,now),reason);
        unknown(inspect(a,f.cc,f.e,now),reason);
    };
    auto a=f.e; a.pending=true; reject(a,Signal::Pending);
    a=f.e; a.pan.waiting=true; reject(a,Signal::PanUnconfirmed);
    a=f.e; ++a.pan.notices; reject(a,Signal::PanUnconfirmed);
    a=f.e; ++a.pan.notices; ++a.pan.confirmed; reject(a,Signal::Changed);
    a=f.e; a.port.phase=Port::Failed; reject(a,Signal::PortUnavailable);
    a=f.e; ++a.port.generation; reject(a,Signal::PortChanged);
    a=f.e; ++a.port.sampled; reject(a,Signal::PortChanged);
    a=f.e; ++a.port.contract.rdo; reject(a,Signal::PortChanged);
    a=f.e; --a.port.contract.generation; reject(a,Signal::PortUnconfirmed);
    a=f.e; ++a.port.events.indications; reject(a,Signal::PortUnconfirmed);
    a=f.e; a.port.events.enabled=false; reject(a,Signal::PortUnconfirmed);
    a=f.e; a.port.events.lastStatus^=1; reject(a,Signal::PortChanged);
    a=f.e; a.alt.orientation^=1; reject(a,Signal::Changed);
    a=f.e; a.alt.withdraw(nx_alt::Sample::Change); reject(a,Signal::PanInvalid);
    // PAN and Alt counters can have different origins. Each must be stable.
    ++f.e.alt.events;
    assert(f.get().event==2);
    ++f.cc.generation; unknown(f.get(),Signal::Contact);
    f=Fixture{}; f.cc.failedApid=0; unknown(f.get(),Signal::Contact);
    f=Fixture{}; f.cc.raw.misc|=4; unknown(f.get(),Signal::Contact);
    f=Fixture{}; f.e.port.status|=0x0040; unknown(f.get(),Signal::PortChanged);
    f=Fixture{}; f.e.port.status|=1u<<20; unknown(f.get(),Signal::Assignment);
}
} // namespace

int main() {
    matrix();
    edges();
    freshness();
    changes();
    return 0;
}
