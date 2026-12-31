// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxOtgSense.h"
#include <assert.h>
#include <string.h>

namespace {
using namespace nx_otg;
using Input=nx_battery::UsbInput::View;
using Reading=nx_battery::Reading;
using Port=nx_ucsi::View;

// 27867a2, unpowered hub with keyboard/mouse. The gen 10 sample was
// expired by the time of USBIN GET 2. The paired timestamps below are
// synthetic so we can test both orderings independently.
Port stable() {
    Port p{Port::Ready,10,0x403d0000,0x110,0,31000};
    p.events={true,true,1,6,6,0x403d5804,9};
    p.contract={10,0,0};
    return p;
}
constexpr Input input{Input::Ready,2,0,5084000,0,31125};
constexpr Reading battery{6,87,0,2,8350000,-372000,306,30000,30900};
constexpr nx_qmp::Contact cc{10,0x403d0000,0xc9,0,8,0xb9,true};
constexpr auto now=31352ull;

void telemetry() {
    auto p=stable();
    const auto test=[](Port a,Input b=input,Reading c=battery,uint64_t at=now){
        return inspect(a,b,c,at);
    };
    assert(test(p)==Observation::Near5V);
    assert(!strcmp(name(test(p)),"usbin-near5"));
    p.phase=Port::Expired;
    assert(test(p)==Observation::NoPort);
    p=stable();
    assert(test(p,input,battery,35000)==Observation::NoPort);
    assert(test(p,input,battery,30999)==Observation::NoPort);
    auto i=input;
    i.sampled=p.sampled;
    assert(test(p,i)==Observation::Unpaired);
    i.sampled=now+1;
    assert(test(p,i)==Observation::NoInput);
    i=input;
    i.error=1;
    assert(test(p,i)==Observation::NoInput);
    i=input;
    i.uv=0;
    assert(test(p,i)==Observation::Zero);
    i.uv=-1;
    assert(test(p,i)==Observation::NoInput);
    i.uv=4499999;
    assert(test(p,i)==Observation::Outside);
    i.uv=4500000;
    assert(test(p,i)==Observation::Near5V);
    i.uv=5500001;
    assert(test(p,i)==Observation::Outside);
    i.uv=5500000;
    i.ua=1;
    assert(test(p,i)==Observation::Current);
    i.ua=-1;
    assert(test(p,i)==Observation::Current);
    i.ua=INT32_MIN;
    assert(test(p,i)==Observation::NoInput);
    auto b=battery;
    b.usb=1;
    assert(test(p,input,b)==Observation::Battery);
    b=battery;
    b.ua=99;
    assert(test(p,input,b)==Observation::Battery);
    b=battery;
    b.completedMs=p.sampled+1;
    assert(test(p,input,b)==Observation::Unpaired);
    b=battery;
    b.sampledMs=25999;
    b.completedMs=26000;
    assert(test(p,input,b)==Observation::Unpaired);
    b.sampledMs=now-Reading::maxAgeMs;
    assert(test(p,input,b)==Observation::Battery);
    for (unsigned bit=0;bit<32;++bit) {
        p=stable();
        p.status^=1u<<bit;
        assert(test(p)==Observation::Changed);
    }
    p=stable();
    --p.events.confirmed;
    assert(test(p)==Observation::Changed);
    p=stable();
    p.events.lastStatus=0x202a0800;
    assert(test(p)==Observation::Changed);
    p.events.lastStatus=0x403d8000;
    assert(test(p)==Observation::Changed);
    p=stable();
    --p.contract.generation;
    assert(test(p)==Observation::Changed);
    p=stable();
    p.contract.rdo=0x10000000;
    assert(test(p)==Observation::Changed);
}

void observedCc() {
    auto p=stable();
    auto c=cc;
    assert(contact(c,p)==Contact::NoDetect);
    assert(!strcmp(name(contact(c,p)),"rd-no-detect"));
    // Even a matching ADC value can never bypass the existing grant.
    assert(!c.matchesAttachment(10,p.status,false));
    c.misc=0xcb;
    assert(contact(c,p)==Contact::NoDetect);
    assert(!c.matchesAttachment(10,p.status,true));
    c=cc;
    c.valid=false;
    assert(contact(c,p)==Contact::Invalid);
    c=cc;
    ++c.generation;
    assert(contact(c,p)==Contact::Invalid);
    c=cc;
    c.misc|=4;
    assert(contact(c,p)==Contact::Fault);
    c=cc;
    c.misc|=0x10;
    assert(contact(c,p)==Contact::Fault);
    c=cc;
    c.sink=8;
    assert(contact(c,p)==Contact::Other);
    c=cc;
    c.src=1;
    assert(contact(c,p)==Contact::Other);
    c=cc;
    c.sm=0xc2;
    assert(contact(c,p)==Contact::Other);
    c=cc;
    c.misc|=0x20;
    assert(contact(c,p)==Contact::Other);
    c.sm=0x39;
    assert(contact(c,p)==Contact::Detect);
    p.phase=Port::Expired;
    assert(contact(c,p)==Contact::Invalid);
}
}
int main() {
    telemetry();
    observedCc();
}
