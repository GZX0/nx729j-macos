// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "nx729j_hub_hid_fixture.h"

enum class Fault { None, Disconnected, Late, Slot, BadAddress, Status, Change, Live,
                   NoReset, Reject, BadConfig, Duplicate, Ep0, StopDuringAddress, Short, Policy };
struct Bus {
    bool valid=true;
    unsigned now=0,controls=0,closures=0,opened=0,resets=0,updated=0,inProgress=0;
    unsigned addresses=0,protocols=0,configured=0,wait=0;
    unsigned hubStatus=0,deviceStatus=1,selection=1,statusChecks=0,selectionChecks=0;
    Fault fault=Fault::None;
    unsigned bits[8]{},changes[8]{};
    Child child[8]{};
    void add(unsigned id,unsigned p,unsigned speed=Low) {
        assert(id && id<8);
        changes[id]=1;
        bits[id]=0x101;
        child[id]={};
        child[id].init(p,speed);
    }
    void remove(unsigned id) { bits[id]=0x100; changes[id]=1; }
    bool live(uint64_t epoch) const { assert(epoch==123); return valid; }
    unsigned address(unsigned parent,unsigned root,unsigned id,unsigned speed,unsigned tt) {
        assert(valid && parent==1 && root==2 && tt==8 && speed==child[id].speed);
        assert(inProgress==id && now>=wait+10 && (bits[id]&3)==3 && !changes[id]);
        inProgress=0;
        if (fault==Fault::Slot) return 0;
        if (fault==Fault::BadAddress) return 1;
        if (fault==Fault::Duplicate && addresses) return 2;
        assert(++opened<=4);
        ++addresses;
        if (fault==Fault::StopDuringAddress) valid=false;
        return child[id].slot=id+1;
    }
    bool branch(unsigned,const HubConfig &) { assert(false);return false; }
    bool outlet(unsigned,unsigned,bool) { assert(false);return false; }
    bool translator(unsigned,const HubDetails &) { assert(false);return false; }
    bool packet(unsigned slot,unsigned mps) {
        auto &d=child[slot-1];
        assert(valid && slot==d.slot && d.speed==Full && mps==16);
        ++updated;
        return fault!=Fault::Ep0;
    }
    bool configure(unsigned slot,const Endpoint *ep,unsigned count,unsigned maxMa) {
        auto &d=child[slot-1];
        assert(valid && d.slot==slot && count==d.cfg[4] && !d.features && maxMa==50);
        for (unsigned n=0;n<count;++n) {
            assert(ep[n].interface==n && ep[n].protocol==d.cfg[16+25*n]);
            assert(ep[n].address==d.cfg[29+25*n] && ep[n].packet==8 && ep[n].interval==10);
        }
        ++configured; return fault!=Fault::Policy;
    }
    bool control(unsigned slot,unsigned kind,unsigned req,unsigned arg,unsigned index,
                 uint8_t *data,unsigned n) {
        assert(valid && (data!=nullptr)==(n!=0));
        ++controls;
        if (slot==1) {
            assert(index<8);
            unsigned &s=bits[index], &change=changes[index];
            if (kind==0x80) {
                assert(!index && !arg);
                if (!req) {
                    assert(n==2);
                    data[0]=uint8_t(deviceStatus);data[1]=uint8_t(deviceStatus>>8);
                    ++statusChecks;
                } else {
                    assert(req==8 && n==1);data[0]=uint8_t(selection);
                    ++selectionChecks;
                }
            } else if (kind==0xa0) {
                assert(n==4 && !index && !req && !arg);
                for (unsigned i=0;i<4;++i) data[i]=uint8_t(hubStatus>>(8*i));
                if (fault==Fault::Status) data[0]=2;
            } else if (kind==0xa3) {
                assert(index && n==4 && !req && !arg);
                data[0]=uint8_t(s);data[1]=uint8_t(s>>8);
                data[2]=uint8_t(change);data[3]=uint8_t(change>>8);
            } else {
                assert(kind==0x23 && !n && index && arg!=8); // no PORT_POWER writes
                if (req==3) {
                    assert(arg==4 && !inProgress && now>=100 && (s&0x101)==0x101);
                    ++resets;inProgress=index;
                    if (fault==Fault::NoReset) { s|=16; return true; }
                    s|=2|(child[index].speed==Low?0x200:child[index].speed==High?0x400:0);
                    change|=16;
                } else {
                    assert(req==1);
                    if (arg==1) s&=~2u;
                    else {
                        assert(arg==16 || arg==17 || arg==20);
                        change&=~(1u<<(arg-16));
                        if (arg==20) wait=now;
                    }
                }
            }
            return true;
        }
        auto &d=child[slot-1];
        assert(slot==d.slot && slot>1);
        if (kind==0x80 && req==6) {
            assert(!index);
            if (arg==0x100) {
                uint8_t id[]{18,1,0,2,0,0,0,uint8_t(d.mps),1,2,3,4,0,1,0,0,0,1};
                assert(n==8 || n==18);
                if (fault==Fault::Change && n==18) ++id[7];
                memcpy(data,id,n);
            } else {
                assert(arg==0x200 && (n==9 || n==d.cfg[2]));
                memcpy(data,d.cfg,n);
                if (n>9 && fault==Fault::BadConfig) data[14]=8;
            }
            return fault!=Fault::Short;
        }
        if (kind==0x81) {
            assert(req==6 && arg==0x2200 && d.features==1);
            d.descriptor(index,n,data);
        } else if (!kind && req==9) {
            assert(!n && !index && arg==1 && configured);
            ++d.features;
        } else if (kind==0x80 && req==8) {
            assert(!arg && !index && n==1 && d.features==1);data[0]=1;
        } else {
            assert(kind==0x21 && req==0x0b && !arg && !n && index<d.cfg[4] && d.features);
            ++protocols;
            if (fault==Fault::Reject) return false;
        }
        return true;
    }
    int interrupt(unsigned slot,const Endpoint &ep,uint8_t *dst,unsigned cap) {
        auto &d=child[slot-1];
        assert(valid && cap>=8 && d.slot==slot && d.features==1);
        if (ep.address!=d.ep) return 0;
        if (fault==Fault::Disconnected) remove(slot-1);
        if (fault==Fault::Late) changes[slot-1]=1;
        if (fault==Fault::Live) valid=false;
        memcpy(dst,d.input,8);
        d.ep=0;
        return d.size;
    }
    bool quarantined(unsigned) { return false; }
    void close(unsigned slot,bool) {
        assert(opened && child[slot-1].slot==slot);
        child[slot-1].slot=0;
        --opened;++closures;
    }
};
struct Fixture {
    Bus bus;
    Sink sink;
    Session<Bus,Sink> s{bus,sink};
    bool start(unsigned n=2) { return s.start(123,1,2,config(),hub(n)); }
    bool tick(unsigned ms) { bus.now=ms; return s.poll(ms); }
    bool run(unsigned n=2,unsigned limit=240) {
        if (!start(n)) return false;
        for (unsigned t=0;t<=limit;t+=10) if (!tick(t)) return false;
        return true;
    }
    void stopped() {
        s.stop();s.stop();
        assert(!s.running() && s.count()==0 && !bus.opened);
        assert(!s.poll(0) && !s.start(123,1,2,config(),hub(2)));
    }
};

static void testLateInput() {
    for (unsigned mode=0;mode<4;++mode) {
        Fixture f;
        auto cfg=config();
        auto h=hub(2);
        if (mode==1) {cfg.selfPowered=false;f.bus.deviceStatus=0;}
        if (mode==2) h.fixed=2;
        f.bus.bits[1]=mode==3?0:0x100;
        assert(f.s.start(123,1,2,cfg,h) && !f.s.waitingForInput());
        assert(f.tick(0) && f.s.waitingForInput()==(mode==0));
        if (!mode) {
            assert(f.tick(3200) && f.s.waitingForInput() && !f.s.count());
            f.bus.add(1,Keyboard);
            assert(f.tick(3300) && !f.s.waitingForInput());
            for (unsigned t=3310;t<=3580;t+=10) assert(f.tick(t));
            assert(f.s.count()==1 && !f.s.waitingForInput());
        }
        f.stopped();
        assert(!f.s.waitingForInput());
    }
}
static void testInputs() {
    Fixture f;
    f.bus.add(1,Keyboard);
    f.bus.add(2,Mouse,Full);
    assert(f.run() && f.s.running() && f.s.count()==2);
    assert(!f.s.keyboardReports() && !f.s.mouseReports());
    assert(f.bus.updated==1 && f.bus.protocols==2 && f.bus.resets==2);
    f.bus.child[1].packet(0x81,8,2,0,4);
    f.bus.child[2].packet(0x82,4,0xff,0xf1,0x7f);
    assert(f.tick(242) && f.sink.reports==2 && f.sink.key[0]==2 && f.sink.key[2]==4);
    assert(f.sink.mouse[0]==7 && f.sink.mouse[1]==0xf1 && f.sink.mouse[2]==0x7f);
    assert(f.tick(244) && f.sink.reports==2);
    assert(f.s.keyboardReports()==1 && f.s.mouseReports()==1);
    f.bus.child[1].packet(0x81,8,2,0,1);
    assert(f.tick(246) && !f.sink.key[0] && !f.sink.key[2]);
    f.bus.remove(2);
    assert(f.tick(345) && f.s.count()==1 && !f.sink.mouse[0]);
    f.bus.add(2,Mouse,High);
    for (unsigned t=350;t<625;t+=10) assert(f.tick(t));
    assert(f.s.count()==2 && f.bus.updated==1);
    f.stopped();
    assert(f.sink.closed==3);
    assert(f.s.keyboardReports()==1 && f.s.mouseReports()==1);
}
static void testReceiver() {
    Fixture f;
    f.bus.add(1,3,Full);
    assert(f.run() && f.s.count()==2 && f.bus.opened==1 && f.bus.protocols==2);
    f.bus.child[1].packet(0x82,3,3);
    assert(f.tick(241) && f.sink.mouse[0]==3);
    assert(!f.s.keyboardReports() && f.s.mouseReports()==1);
    f.bus.child[1].packet(0x81,8,1,0,0x2c);
    assert(f.tick(242) && f.sink.key[0]==1);
    f.bus.valid=false;
    assert(!f.tick(243) && f.s.failure()==Failure::Lease);
    assert(f.bus.closures==1 && f.sink.closed==2);
    assert(f.s.keyboardReports()==1 && f.s.mouseReports()==1);
    f.stopped();
}
static void testErrors() {
    const Fault before[]={Fault::Slot,Fault::BadAddress,Fault::Change,Fault::Ep0,Fault::StopDuringAddress,
                     Fault::Reject,Fault::Short,Fault::Policy,Fault::Status,Fault::NoReset};
    for (auto fault:before) {
        Fixture f;
        f.bus.fault=fault;
        f.bus.add(1,Keyboard,Full);
        assert(!f.run(2,700) && !f.s.count() && !f.bus.opened && !f.sink.calls);
        f.stopped();
    }
    const Fault during[]={Fault::Disconnected,Fault::Late,Fault::Live};
    for (auto fault:during) {
        Fixture f;f.bus.add(1,Mouse);assert(f.run());
        f.bus.fault=fault;f.bus.child[1].packet(0x82,3,7);
        assert(f.tick(241)==(fault!=Fault::Live));
        assert(!f.s.count() && !f.sink.mouse[0] && f.sink.reports==1);
        assert(!f.s.keyboardReports() && !f.s.mouseReports());
        f.stopped();
    }
    {
        Fixture f;f.bus.add(1,Keyboard);assert(f.run());
        f.bus.child[1].packet(0x81,7,1);assert(!f.tick(241));f.stopped();
    }
    {
        Fixture f;f.bus.add(1,Mouse);assert(f.run());f.bus.changes[1]=8;
        assert(!f.tick(345) && f.s.failure()==Failure::Power);f.stopped();
    }
    {
        Fixture f;f.bus.add(1,Mouse);assert(f.run());assert(!f.tick(1));f.stopped();
    }
    {
        Fixture f;f.bus.add(1,3);f.sink.failAttach=2;assert(!f.run());
        assert(f.sink.closed==1 && !f.bus.opened);f.stopped();
    }
    {
        Fixture f;f.bus.add(1,Mouse);f.bus.add(2,Mouse);f.bus.fault=Fault::Duplicate;
        assert(!f.run() && f.bus.closures==1);f.stopped();
    }
    {
        Fixture f;f.bus.add(1,Mouse);f.bus.fault=Fault::BadConfig;
        assert(f.run() && !f.bus.opened && !f.s.count() && !f.bus.configured);
        assert(!(f.bus.bits[1]&2) && (f.bus.bits[1]&0x100));f.stopped();
    }
    {
        Fixture f;f.bus.add(1,Mouse);assert(f.run());f.sink.failed=true;
        f.bus.child[1].packet(0x82,3,2);
        assert(!f.tick(241) && f.s.failure()==Failure::Input);f.stopped();
        assert(!f.s.keyboardReports() && !f.s.mouseReports());
    }
    {
        Fixture f; f.bus.valid=false;
        assert(!f.start() && !f.bus.controls);
    }
}
static void testBounds() {
    Fixture f;
    for (unsigned j=1;j<=5;++j) f.bus.add(j,Mouse);
    assert(f.run(5,340) && f.s.count()==4 && f.bus.opened==4 && f.bus.resets==4);
    f.bus.remove(1);
    for (unsigned t=350;t<=400;t+=10) assert(f.tick(t));
    assert(f.s.count()==4 && f.bus.resets==5 && f.sink.open[5][Mouse]);
    f.stopped();
}
static void testSupply() {
    {
        Fixture f;
        f.bus.add(1,Keyboard);
        assert(f.run() && f.bus.statusChecks==3 && f.bus.selectionChecks==3);
        for (unsigned t=241;t<300;++t) assert(f.tick(t));
        assert(f.bus.statusChecks==3 && f.bus.selectionChecks==3);
        f.bus.deviceStatus=0;
        assert(!f.tick(300) && f.s.failure()==Failure::Power);
        assert(f.bus.statusChecks==4 && f.bus.selectionChecks==3 && f.sink.closed==1);
        f.stopped();
    }
    {
        Fixture f;
        f.bus.add(1,Mouse);
        f.bus.deviceStatus=0;
        auto cfg=config();cfg.selfPowered=false;
        assert(f.s.start(123,1,2,cfg,hub(2)));
        for (unsigned t=0;t<=250;t+=10) assert(f.tick(t));
        assert(f.s.count()==1 && f.bus.statusChecks==3);
        f.bus.selection=0;
        assert(!f.tick(300) && f.s.failure()==Failure::Hub && f.sink.closed==1);
        f.stopped();
    }
    const unsigned changes[]={1,2,1u<<16,2u<<16};
    for (unsigned status:changes) {
        Fixture f;
        f.bus.add(1,Mouse);
        assert(f.run());
        f.bus.hubStatus=status;
        assert(!f.tick(350) && f.s.failure()==Failure::Power && f.sink.closed==1);
        f.stopped();
    }
    const unsigned malformed[]={0,5,0x101,0xffff};
    for (unsigned state:malformed) {
        Fixture f;
        f.bus.deviceStatus=state;
        assert(!f.start() && f.s.failure()==Failure::Power && !f.bus.resets);
    }
    {
        Fixture f;
        f.bus.add(1,Mouse);
        f.bus.bits[1]=1; // physically connected, PORT_POWER not set
        assert(!f.run() && !f.bus.resets && f.s.failure()==Failure::Power);
        f.stopped();
    }
}
static void testDescriptors() {
    Device d; Child c;
    c.init(3);
    uint8_t hdr[9];memcpy(hdr,c.cfg,9);
    assert(Device::parse(hdr,c.cfg,hdr[2],Low,d) && d.count==2);
    for (unsigned n=0;n<hdr[2];++n) assert(!Device::parse(hdr,c.cfg,n,Low,d) && d.count==0);
    const unsigned invalid[]={0,1,2,3,4,5,7,9,10,13,14,18,19,23,24,27,28,29,30,31,33,34,35};
    for (auto i:invalid) {
        uint8_t old=c.cfg[i];c.cfg[i]=0;
        if (old) assert(!Device::parse(hdr,c.cfg,hdr[2],Low,d) && d.count==0);
        c.cfg[i]=old;
    }
    c.cfg[54]=0x81;
    assert(!Device::parse(hdr,c.cfg,hdr[2],Low,d));
    c.cfg[54]=0x82;c.cfg[41]=1;
    assert(!Device::parse(hdr,c.cfg,hdr[2],Low,d));
    assert(!Device::packet(Low,16) && !Device::packet(High,8));
}
static void testAssociations() {
    Child c;
    c.initReceiver();
    Device d;
    const auto parse=[&]() {
        uint8_t header[9]; memcpy(header,c.cfg,sizeof header);
        return Device::parse(header,c.cfg,c.cfg[2],c.speed,d);
    };
    assert(parse() && d.number==1 && d.maxMa==100 && d.count==2);
    assert(d.endpoints[0].interface==1 && d.endpoints[0].protocol==Mouse && d.endpoints[0].address==0x82);
    assert(d.endpoints[1].interface==2 && d.endpoints[1].protocol==Keyboard && d.endpoints[1].address==0x81);
    const struct {unsigned at; uint8_t value;} broken[]={
        {12,1},{13,0},{14,8},{14,9},{18,6},{20,0x82},{21,2},{27,0x81},{27,6},{28,1},
        {32,7},{33,0x0a},{34,0},{34,2},{35,0},{35,1},{35,4},{36,0xff},{37,1},{38,1},
        {42,2},{67,3},{92,1},{95,0xff},{110,0x85},{110,0x82}
    };
    for (auto change:broken) {
        const auto old=c.cfg[change.at];
        c.cfg[change.at]=change.value;
        assert(!parse() && !d.count && !d.number);
        c.cfg[change.at]=old;
    }
    const auto n=c.cfg[2];
    for (unsigned length=34;length<n;++length) {
        c.cfg[2]=uint8_t(length);
        assert(!parse() && !d.count);
    }
    c.cfg[2]=n;
    // A well-formed vendor interface with boot-looking protocol numbers
    // cannot become a keyboard even when no real boot interface remains.
    c.cfg[46]=c.cfg[71]=0;
    assert(!parse() && !d.count);
    c.initReceiver();
    // Both variants also occur independently on composite peripherals.
    memmove(c.cfg+32,c.cfg+40,c.cfg[2]-40); c.cfg[2]-=8;
    assert(parse() && d.count==2);
    c.initReceiver();
    memmove(c.cfg+9,c.cfg+32,c.cfg[2]-32); c.cfg[2]-=23;
    --c.cfg[4]; --c.cfg[11]; --c.cfg[19]; --c.cfg[44]; --c.cfg[69];
    assert(parse() && d.count==2 && d.endpoints[0].interface==0);
}
static void testPointer() {
    Pointer p;
    uint8_t out[4]{};
    constexpr auto n=sizeof Child::scroll;
    const uint8_t wire[]={7,0xfd,1,0xff,0x81};
    for (unsigned i=0;i<n;++i)
        assert(!p.parse(Child::scroll,i,8) && !p.active());
    assert(!p.parse(Child::scroll,n,4));
    assert(p.parse(Child::scroll,n,8) && p.decode(wire,sizeof wire,out));
    assert(out[0]==29 && out[1]==1 && out[2]==255 && out[3]==129);
    for (unsigned i=0;i<65;++i) if (i!=5) assert(!p.decode(wire,i,out));
    assert(!p.decode(nullptr,5,out));
    for (unsigned i=0;i<256;++i) {
        const uint8_t wrong[]={uint8_t(i),0,0,0,0};
        assert(p.decode(wrong,5,out)==(i==7));
        const uint8_t axis[]={7,0,0,0,uint8_t(i)};
        assert(p.decode(axis,5,out)==(i!=128));
        if (i!=128) assert(out[3]==i);
    }
    const uint8_t packed[]={
        5,1,9,2,0xa1,1,5,9,0x19,1,0x29,3,0x15,0,0x25,1,0x75,1,0x95,3,0x81,2,
        0x75,5,0x95,1,0x81,1,5,1,9,0x31,9,0x30,0x16,0,0xf8,0x26,0xff,7,
        0x75,12,0x95,2,0x81,6,9,0x38,0x15,0x81,0x25,127,0x75,8,0x95,1,0x81,6,0xc0
    };
    assert(p.parse(packed,sizeof packed,5) && !p.id && p.length==5);
    for (unsigned i=0;i<4096;++i) {
        const auto j=4095-i;
        const uint8_t split[]={0xe6,uint8_t(i),uint8_t(i>>8 | j<<4),uint8_t(j>>4),2};
        auto value=[](unsigned a) {
            const int v=a<2048?int(a):int(a)-4096;
            return uint8_t(v< -127?-127:v>127?127:v);
        };
        assert(p.decode(split,5,out) && out[0]==6 && out[1]==value(j) && out[2]==value(i) && out[3]==2);
    }
    // Each malformed item either falls back or still describes fields
    // entirely contained in the same interrupt endpoint.
    uint8_t scratch[n]{};
    for (unsigned i=0;i<n;++i) for (unsigned j=0;j<=255;++j) {
        memcpy(scratch,Child::scroll,n); scratch[i]=uint8_t(j);
        if (!p.parse(scratch,n,8)) {assert(!p.active()); continue;}
        assert(p.length>0 && p.length<=8 && p.x.width && p.y.width && p.buttons<=8);
        uint8_t frame[8]{}; if (p.id) frame[0]=p.id;
        assert(p.decode(frame,p.length,out) && !out[0] && !out[1] && !out[2] && !out[3]);
    }
    // A three-byte boot layout with no extra controls is left alone.
    const uint8_t boot[]={
        5,1,9,2,0xa1,1,5,9,0x19,1,0x29,3,0x15,0,0x25,1,0x75,1,0x95,3,0x81,2,
        0x75,5,0x95,1,0x81,1,5,1,9,0x30,9,0x31,0x15,0x81,0x25,0x7f,
        0x75,8,0x95,2,0x81,6,0xc0
    };
    assert(!p.parse(boot,sizeof boot,8) && !p.active());
}
int main() {
    testLateInput();
    testInputs();testReceiver();testErrors();testBounds();testSupply();testDescriptors();
    testAssociations();testPointer();
    return 0;
}
