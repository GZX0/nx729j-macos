// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise physical-hub request handling on the same event-ring emulator
// as the original limited keyboard/mouse path.
#define main legacy_transfer_tests
#include "nx729j_hid_transfer.cpp"
#undef main

static void physical(unsigned stride) {
    Setup f(stride,10,233,251);
    f.hw.nativeMode();
    assert(!f.tx.assigned(1) && f.start() && f.tx.handoff(config()));
    assert(f.tx.assigned(1)==1 && !f.tx.assigned(0) && !f.tx.assigned(2));
    uint8_t buf[512]{};
    assert(f.tx.hubDescriptor(0x100,buf,18) && buf[4]==9 && buf[8]==0xd1);
    assert(f.tx.hubDescriptor(0x200,buf,25) && buf[18]==7 && buf[20]==0x81);
    assert(f.tx.hubDescriptor(0x2900,buf,9) && buf[2]==2 && buf[5]==50);
    const auto writes=f.hw.writes;
    assert(!f.tx.handoff(config()) && !f.tx.hubDescriptor(0x300,buf,8) &&
           !f.tx.hubDescriptor(0x2900,buf,11) && !f.tx.hubDescriptor(0x100,buf,17) &&
           !f.tx.hubDescriptor(0x200,nullptr,9) && writes==f.hw.writes);
    f.hw.attach(1,Keyboard|Mouse,Full);
    f.hw.device[1].wheel();
    assert(!f.tx.bitmap(buf,2));
    f.hw.statusEvent(2);
    assert(f.tx.control(1,0x23,1,16,1,nullptr,0) && f.tx.bitmap(buf,2)==1 && buf[0]==2);
    assert(f.tx.control(1,0x23,3,4,1,nullptr,0) && f.tx.control(1,0x23,1,20,1,nullptr,0));
    auto slot=f.tx.address(1,1,1,Full,8);
    assert(slot==2 && f.tx.assigned(slot)==2);
    assert(f.tx.control(slot,0x80,6,0x100,0,buf,8) && buf[7]==16 && f.tx.packet(slot,buf[7]));
    uint8_t h[9]{};
    Device dev;
    assert(f.tx.control(slot,0x80,6,0x200,0,h,9) &&
           f.tx.control(slot,0x80,6,0x200,0,buf,h[2]) &&
           Device::parse(h,buf,h[2],Full,dev) && dev.count==2);
    assert(f.tx.configure(slot,dev.endpoints,2,dev.maxMa) && f.tx.assigned(slot)==2);
    assert(f.tx.control(slot,0,9,dev.number,0,nullptr,0));
    for (auto &ep:dev.endpoints) {
        assert(!f.tx.nativeProtocol(slot,ep,0));
        assert(!f.tx.reportDescriptor(slot,ep,buf,ep.reportBytes+1));
        assert(f.tx.reportDescriptor(slot,ep,buf,ep.reportBytes));
        assert(buf[0]==5 && buf[ep.reportBytes-1]==0xc0);
        assert(!f.tx.reportDescriptor(slot,ep,buf,ep.reportBytes));
        assert(f.tx.nativeProtocol(slot,ep,0) && f.tx.nativeProtocol(slot,ep,1));
        assert(!f.tx.nativeProtocol(slot,ep,2) && !f.tx.interrupt(slot,ep,buf,64));
        assert(!f.tx.nativeProtocol(slot,ep,0));
    }
    for (unsigned i=0;i<348;++i) {
        assert(!f.tx.bitmap(buf,2) && !f.tx.bitmap(buf,2));
        f.hw.report(1,0x82,5,7,i&31,1);
        f.hw.statusEvent(4,1+(i&1));
        assert(f.tx.bitmap(buf,2)==int(1+(i&1)) && buf[0]==4 && (!(i&1) || !buf[1]));
        assert(f.tx.interrupt(slot,dev.endpoints[1],buf,64)==5 && buf[0]==7 && buf[1]==(i&31));
        assert(!f.tx.interrupt(slot,dev.endpoints[0],buf,64));
    }
    assert(f.hw.statusIn.wraps>10 && f.hw.indications==349 && !f.hw.erdpFence);
    assert(!f.tx.bitmap(buf,2));
    f.tx.close(slot,false);
    assert(!f.tx.assigned(slot) && f.tx.finish() && !f.hw.selection &&
           !f.hw.statusPending && f.hw.closes==2 && !f.hw.enabledOutlets);
    assert(!f.tx.assigned(1) && !f.tx.finish());
}
static void statusErrors() {
    for (unsigned fail=0;fail<14;++fail) {
        Setup f(64,0,0,0,fail==0);
        f.hw.nativeMode();
        HubConfig c=config();
        assert(f.start());
        if (fail==1) c.selfPowered=false;
        if (fail==2) c.interval=1;
        if (fail==3) c.packet=c.payload=3;
        if (fail<=3) { assert(!f.tx.handoff(c) && !f.hw.indications);continue; }
        assert(f.tx.handoff(c) && f.tx.bitmap(f.hw.data,1)==0);
        uint8_t buf[2]{};
        switch (fail) {
        case 4:f.hw.statusEvent(0);break;
        case 5:f.hw.statusEvent(8);break;
        case 6:f.hw.statusEvent(0x102,2);break;
        case 7:f.hw.fault=Fault::OldInterrupt;f.hw.statusEvent(2);break;
        case 8:f.hw.held=false;break;
        case 9:f.hw.noStop=true;assert(!f.tx.finish() && f.hw.selection);continue;
        case 10:f.hw.stopLate=true;assert(f.tx.finish() && !f.hw.selection);continue;
        case 11:f.hw.fault=Fault::Detached;break;
        case 12:f.hw.event(f.hw.statusPending,1,3,26,2);break;
        default:f.hw.event(f.hw.statusPending,1,3,13,1);f.hw.statusEvent(4);break;
        }
        assert(f.tx.bitmap(buf,2)<0 && !f.tx.finish() && !f.hw.closes && f.hw.selection==1);
    }
}

int main() {
    physical(64); physical(32); statusErrors();
    return 0;
}
