// SPDX-License-Identifier: BSD-2-Clause-Patent
// Board worker and live DMA. The packet-transfer fixture separately runs
// NxUsbPort against a volatile register map with the reviewed HAL.
#pragma once
#if WITH_PC
#include "NxAcmPeripheral.h"
#include "nx729j_ncm_fixture.h"
#endif
extern "C" unsigned nx_pc_input(unsigned gen) {
    assert(!M::locked);
    return pcCase && !watch && gen==generation ? pairId : 0;
}
extern "C" bool nx_pc_network_ready() {
    assert(pcCase && !M::locked && !watch && !M::maps && !M::writes);
    return !pcIs("pc-net-lock");
}
static bool netReport(const char *tag) {
    const int n=nx_ncm_text(line,sizeof line);
    assert(n>0 && unsigned(n)==strlen(line) && unsigned(n)<sizeof line);
    return strstr(line,tag);
}
extern "C" bool nx_pc_begin(unsigned gen,unsigned pair) {
    assert(pcCase && gen==generation && pair==pairId && !watch && !M::locked && !M::maps);
    if (pcIs("pc-lease")) return false;
    watch=gen;
    return true;
}
static bool pcReport(const char *tag) {
    const int n=nx_pc_text(line,sizeof line);
    assert(n>0 && unsigned(n)==strlen(line) && unsigned(n)<sizeof line);
    return strstr(line,tag);
}
#if WITH_PC
struct PcWire {
    unsigned step=0;
    bool prepare() {return !M::locked;}
    bool bindComputer(unsigned value) {return value==bytes[1][0x0b];}
    bool networkOnly() {return !step && pcIs("pc-net");}
    bool healthy() {return true;}
    bool dualPeripheralReady() {
        return nx_usb::dual_detail::Pair{word(0xa6f8810),word(0xa6f8830)}.matches(step);
    }
    nx_usb::Vbus physicalVbus() {assert(!M::locked);return nx_usb::Vbus::Present;}
    bool readPhysical(uint64_t a,uint32_t &v) {assert(!M::locked);v=word(unsigned(a));return true;}
    bool writeDualScratch(uint64_t a,uint32_t v) {
        using namespace nx_usb::dual_detail;
        assert(!M::locked && step<4 && a==(step%2?ss:hs));
        const Pair pair{word(0xa6f8810),word(0xa6f8830)};
        assert(pair.matches(step) && v==pair.next(step));
        word(unsigned(a))=v; ++step;return true;
    }
    uint32_t rd(uint32_t off) {assert(!M::locked);return word(0xa600000+off);}
    void wr(uint32_t off,uint32_t v) {
        assert(!M::locked && off>=0xc000 && off<0xc860 && M::writes==16);
        auto &w=word(0xa600000+off);
        w=v;
        if (off==0xc704) {
            w&=~(1u<<30);
            word(0xa60c70c)=(v>>31)?0:0xd24a74;
        }
        if (off==0xc40c) w=0;
        if (off>=0xc800 && (off&15)==12) w&=~0x400u;
    }
    void barrier() {assert(!M::locked);}
    void udelay(unsigned us) {assert(!M::locked);IODelay(us);}
    uint64_t nowUs() {return uint64_t(epoch)*1000+elapsed;}
};
#endif
namespace nx_usb::pc {
extern "C" bool nx_pc_run(const Backend *b,Activity *result) {
    assert(b && b->valid() && result && b->misc==bytes[1][11] && b->config.generation==generation);
    assert(!M::locked && !M::frees && M::writes==16 && watch==generation && !ended);
    assert(b->local(b->context,window,b->config) && b->verify(b->context,window,b->config,false));
    auto c=b->config;
    ++c.cbar;
    assert(!b->local(b->context,window,c) && !b->verify(b->context,window,c,true));
    auto w=window;
    ++w.data;
    assert(!b->local(b->context,w,b->config) && !b->verify(b->context,w,b->config,false));
    if (pcIs("pc-net")) {
        assert(b->network);
#if WITH_PC
        nx_ncm_test::Guard guard;
        Peripheral<PcWire,ncm::Channel> nd;
        assert(nd.pipe().prepare(guard.sync()) && nd.start(*b));
        assert(nd.poll() && netReport("ncm=running") && netReport("node=0") &&
               pcReport("acm=reserved") && !nd.pipe().inUse());
        for (unsigned i=0;i<1210;++i) {IODelay(1000);assert(nd.poll());}
        assert(trips>=2 && M::locks>=10);
        pcQuit=true;
        assert(!nd.poll() && nd.halt());
        *result=nd.activity();
        assert(result->network && result->halted && result->stage==Restored);
#else
        pcQuit=true;assert(!b->monitor(b->context));
        result->network=true;result->stage=Restored;result->halted=true;
#endif
        return true;
    }
    assert(!b->network);
#if WITH_PC
    Peripheral<PcWire> d;
    assert(d.start(*b) && d.phase()==Phase::Online);
    Peripheral<PcWire>::registered(&d);
    assert(d.poll() && pcReport("acm=running") && pcReport("node=1"));
    assert(word(0xa60c704)>>31 && !b->verify(b->context,window,b->config,false));
    assert(b->verify(b->context,window,b->config,true));
    for (unsigned i=0;i<1210;++i) {IODelay(1000);assert(d.poll());}
    assert(trips>=2 && M::locks>=10 && !M::locked);
#else
    assert(b->monitor(b->context));
#endif
    if (pcIs("pc-dead")) {
        pcLost=true;
    } else if (pcIs("pc-thermal")) {
        thermalResult=1;
        for (unsigned i=0;i<10;++i) {IODelay(100000);if (!b->monitor(b->context)) break;}
    } else if (pcIs("pc-td")) {
        M::reg(M::cb+0x58)|=2;
        IODelay(210000);
    } else pcQuit=true;
    assert(!b->monitor(b->context));
#if WITH_PC
    assert(!d.poll());
    const bool ok=d.halt();
    *result=d.activity();
    if (pcIs("pc-td")) {assert(!ok && result->scratch==2);return false;}
    assert(ok && result->halted && result->scratch==4 && result->stage==Restored);
    assert(!(word(0xa60c704)>>31) && word(0xa6f8810)==0x10000000 && !word(0xa6f8830));
#else
    if (pcIs("pc-td")) return false;
    result->stage=Restored;result->halted=true;
#endif
    return true;
}
}
static void testComputer(const char *mode) {
    pcCase=mode; passive=true;
    assert(!nx_pc_text(nullptr,32) && !nx_pc_text(line,0) && pcReport("acm=idle"));
    assert(!nx_ncm_text(nullptr,128) && !nx_ncm_text(line,0) && netReport("ncm=idle"));
    generation=8;
    negotiated=nx_hid_watch::computerWord;
    bytes[1][6]=8; bytes[1][10]=0x19;
    if (pcIs("pc-reverse")) {word(0xf10b004)=1;bytes[1][11]=0xab;}
    word(0xa60c144)=0x1092486;
    word(0xa60c158)=0x1834003f;
    word(0xa60c15c)=0x8a00d86;
    word(0xa60c300)=0x43;
    word(0xa60c304)=0x43030d;
    word(0xa60c308)=0x3500083;
    word(0xa60c380)=0x313;
    word(0xa60c700)=4;
    assert(nx_pc_check_submit(2)==-EINVAL && nx_pc_submit(2)==-EINVAL && nx_ncm_submit(3)==-EINVAL);
    assert(nx_ncm_submit(generation)==-EAGAIN);
    assert(nx_pc_check_submit(generation-1)==-EAGAIN && nx_pc_submit(generation)==-EAGAIN);
    createFails=true;
    assert(nx_pc_check_submit(generation)==-ENOMEM && !pending && reports("host=idle"));
    createFails=false;
    if (pcIs("pc-fifo")) word(0xa60c308)=0x3500001;
    if (pcIs("pc-busy")) word(0xa60c40c)=4;
    if (pcIs("pc-force")) bytes[2][0xe8]=bytes[2][0xed]=0x40;
    if (pcIs("pc-sm")) bytes[1][10]=0x39;
    if (pcIs("pc-unknown")) negotiated=0x002a0000;
    if (pcIs("pc-rail")) bytes[5][8]=0;
    if (pcIs("pc-heat")) thermalResult=1;
    assert(!nx_pc_check_submit(generation) && pcReport("acm=checking gen=8"));
    assert(nx_pc_check_submit(generation)==-EBUSY && nx_pc_submit(generation)==-EBUSY);
    run();
    assert(!M::maps && !M::writes && !writes && mapped==closed && !watch && !ended);
    assert(nx_pc_check_submit(generation)==-EALREADY && nx_pc_submit(generation)==-EALREADY);
    if (pcIs("pc-fifo") || pcIs("pc-busy") || pcIs("pc-force") || pcIs("pc-sm") ||
        pcIs("pc-unknown") || pcIs("pc-rail") || pcIs("pc-heat")) {
        assert(pcReport("acm=rejected") && pcReport("dma=0 pinned=0"));return;
    }
    if (!pcReport("acm=checked")) fprintf(stderr,"%s: %s\n",mode,line);
    assert(pcReport("acm=checked") && pcReport("fifo=2") && reports("host=idle gen=0"));
    ++generation;
    assert(nx_pc_submit(generation)==-EALREADY);
    pairId+=2; ++epoch;
    assert(nx_pc_submit(generation)==-EAGAIN && nx_ncm_submit(generation)==-EAGAIN);
    --pairId;
    reenter=true;
    if (pcIs("pc-net") || pcIs("pc-net-lock") || pcIs("pc-net-flip")) {
        if (pcIs("pc-net-flip")) {word(0xf10b004)=1;bytes[1][11]=0xab;}
        assert(!nx_ncm_submit(generation) && reports("host=busy") && netReport("ncm=checking gen=9"));
        assert(nx_pc_submit(generation)==-EBUSY && nx_ncm_submit(generation)==-EBUSY);
        run();
        assert(!writes && !pending && !M::locked && !gated && pcReport("acm=reserved"));
        if (pcIs("pc-net")) {
            assert(netReport("ncm=stopped") && netReport("dma=2 pinned=1") &&
                   netReport("halted=1") && reports("step=ncm-stopped"));
            assert(cleanEnd && ended==1 && watch==generation && M::maps && M::writes==16);
        } else assert(netReport("ncm=rejected") && !M::maps && !M::writes && !watch);
        const int stale=watch?-EAGAIN:-EALREADY;
        assert(nx_ncm_submit(generation)==stale && nx_pc_submit(generation)==stale && !pending);
        return;
    }
    if (pcIs("pc-interleave")) {
        negotiated=0x402b0000; bytes[1][6]=2; bytes[1][10]=0x39;
        assert(!nx_host_audit_submit(generation));run();
        assert(!pcReport("acm=checked") && nx_pc_submit(generation)<0);return;
    }
    if (pcIs("pc-share")) {
        nx_usb::powered::displaySteps.level=1;
        assert(nx_pc_submit(generation)==-EALREADY && !pending); return;
    }
    if (pcIs("pc-expire")) epoch+=30000;
    if (pcIs("pc-flip")) {word(0xf10b004)=1;bytes[1][11]=0xab;}
    if (pcIs("pc-unplug")) bytes[1][11]=0;
    if (pcIs("pc-change")) ++word(0xa60c308);
    if (pcIs("pc-event")) pcEvent=true;
    if (pcIs("pc-tune")) {bytes[2][0x51]=10;bytes[2][0x57]=4;}
    if (pcIs("pc-fault")) failMap=calls+3;
    if (pcIs("pc-claim")) nx_acm_status[0]=1;
    if (pcIs("pc-sid")) M::reg(0x804)=0x80000040;
    if (pcIs("pc-corrupt")) M::corrupt=true;
    if (pcIs("pc-dma")) M::failStore=12;
    assert(!nx_pc_submit(generation) && reports("host=busy") && pcReport("acm=checking gen=9"));
    assert(nx_pc_submit(generation)==-EBUSY && nx_host_submit(generation)==-EBUSY);
    run();
    assert(!writes && !M::locked && !pending && !gated);
    if (pcIs("pc-expire") || pcIs("pc-flip") || pcIs("pc-event") || pcIs("pc-change") ||
        pcIs("pc-tune") || pcIs("pc-unplug") || pcIs("pc-fault") || pcIs("pc-lease") || pcIs("pc-claim")) {
        assert(pcReport("acm=rejected") && !M::maps && !M::writes && !watch && mapped==closed);
        assert(reports("host=idle") && nx_pc_submit(generation)==-EALREADY);return;
    }
    assert(ended==1 && watch==generation && M::maps && mapped>closed);
    if (pcIs("pc-sid") || pcIs("pc-corrupt") || pcIs("pc-dma") || pcIs("pc-td")) {
        assert(pcReport("acm=retained") && !cleanEnd && reports("step=acm-retained"));
        assert(M::writes==(pcIs("pc-td")?16u:pcIs("pc-dma")?12u:0u));
    } else {
        assert(pcReport("acm=stopped") && pcReport("dma=2 pinned=1") && reports("step=acm-stopped"));
        assert(cleanEnd==!pcIs("pc-dead"));
    }
    assert(nx_host_rearm(generation)==-EALREADY);
    ++generation; ++pairId;
    assert(nx_host_submit(generation)==-EALREADY && nx_pc_submit(generation)<0);
}
