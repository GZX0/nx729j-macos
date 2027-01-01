// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host execution of ShengExternalDisplay + NxDesktopClient. No IOKit or USB.
#include "nx729j_iomfb_shim.h"
#include "nx_display_class.inc"
static ShengExternalDisplay screen{};
static IOService provider{};
static OriginalLegacySwapRequest request{};
static void edge() {
    portal.vblank(1);model.now+=16666667;
    assert(nx_external_signal(static_cast<IOService *>(&screen)));
    timers[0].fire();
}
static void word(unsigned at,unsigned v){memcpy(request.data+at,&v,4);}
static void compose(Surface *s) {
    request={};
    if (s) memcpy(request.data+kRequestSurfaces,&s,sizeof s);
    word(kRequestDims,screen.width);word(kRequestDims+4,screen.height);
    word(kRequestMasks,1);word(kRequestMasks+4,s?0:1);
    for(unsigned off=kRequestRect0;off<=kRequestRect1;off+=16) {
        word(off+8,screen.width);word(off+12,screen.height);
    }
}
static void queue(Surface *s) {
    assert(!screen.pending && !model.ready);
    compose(s);
    assert(screen.validateSwap(&request));
    screen.pending=&request;
    screen.kickSwapQueue();
}
static unsigned offered() {
    nx_desk::Frame f{};
    unsigned ticket=portal.pull(f);
    assert(ticket && !portal.latched(ticket) && f.valid(screen.width,screen.height));
    assert(f.index==7 || model.address[f.index]);
    model.ready=f.index;
    return ticket;
}
static void complete(Surface *s,bool converted=false) {
    const auto old=model.complete;
    const auto ticket=offered();
    if(!s) assert(model.ready==7);
    else if(!converted) assert(model.address[model.ready]==s->desc.physical);
    else assert(model.address[model.ready]!=s->desc.physical);
    edge();
    assert(!screen.cancelSwapsAfterTimeout() && screen.pending && model.complete==old);
    assert(portal.retire(ticket));
    model.shown=model.ready;model.ready=0;
    edge();
    assert(model.complete==old+1 && !screen.pending);
}
int main(int argc,char **argv) {
    assert(argc==2);
    auto is=[&](const char *k){return !strcmp(argv[1],k);};
    const bool low=is("720");
    const auto m=nx_dp_mode::codes[low?1:2].timing;
    model.now=10000;
    if(is("no-fence"))fencePtr=nullptr;
    if(is("no-timer"))model.failTimer=2;
    assert(screen.startHardware() && model.disconnect==1);
    if(is("no-fence") || is("no-timer")) {
        assert(!screen.start(&provider) && !model.plug && !loop.sources && !nx_external_signal(&screen));
        screen.free();
        return 0;
    }
    assert(screen.start(&provider) && loop.sources==2 && !screen.isMainDisplay());
    assert(nx_external_signal(&screen));timers[0].fire();
    assert(!model.vsync && !model.maps && !model.plug && !portal.broken());
    ShengDpStatusSnapshot status{};
    status.edid.valid=status.dpcd_ok=1;status.dpcd.max_lanes=4;
    status.dpcd.max_link_rate_khz=162000;
    status.edid.modes[0]=m;status.edid.mode_count=1;status.edid.width_cm=50;status.edid.height_cm=29;
    status.edid_bytes=128;
    uint8_t raw[128]={0,255,255,255,255,255,255,0};raw[127]=6;
    const unsigned lanes=(low || is("hbr"))?2:4;
    assert(!portal.publish(8,lanes,m,status,raw));
    status.active_mode=m;
    status.dp_active=status.hpd_state=status.alt_valid=status.active_mode_valid=1;
    status.trained=status.cr_ok=status.eq_ok=1;
    status.four_lane=lanes==4;
    status.link_lanes=uint8_t(lanes);
    status.link_rate_khz=is("hbr")?270000:162000;
    if (is("hbr")) {
        assert(!portal.publish(8,lanes,m,status,raw)); // RBR-only capabilities
        status.dpcd.max_link_rate_khz=810000;
        status.link_rate_khz=162000;
        assert(!portal.publish(8,lanes,m,status,raw)); // advertised but not trained
        status.link_rate_khz=270000;
    }
    status.eq_ok=0;
    assert(!portal.publish(8,lanes,m,status,raw));
    status.eq_ok=1;
    status.active_mode.h_blank++;
    assert(!portal.publish(8,lanes,m,status,raw));
    status.active_mode=m;
    assert(!portal.publish(8,6-lanes,m,status,raw));
    assert(portal.publish(8,lanes,m,status,raw));
    assert(portal.view().khz==status.link_rate_khz);
    if(is("props"))model.failProps=true;
    if(is("early"))portal.suspend();
    assert(nx_external_signal(&screen));timers[0].fire();
    if(is("props") || is("early")){
        assert(!model.plug && !model.maps && !native_external_display_active);
        assert(portal.broken()==is("props"));
        portal.suspend();portal.finish(true);edge();
        assert(portal.view().detached);
        screen.stop(&provider);screen.free();return 0;
    }
    assert(portal.state()==nx_desk::Showing && model.plug==1 && native_external_display_active);
    assert(screen.width==m.h_active && screen.width==model.geometry && screen.height==m.v_active);
    assert(!model.vsync);
    edge();assert(model.vsync==1);
    unsigned pitch=0;
    assert(screen.getDotPitch(&pitch)==0 && pitch==((screen.width*254+2500)/5000));
    assert(screen.setDigitalOutMode(200,2000)==0 && screen.setDigitalOutMode(200,2001)!=0 &&
           screen.setDigitalOutMode(201,2000)!=0);
    Surface surfaces[5]{};
    for(unsigned i=0;i<5;++i) {
        auto &s=surfaces[i];s.width=screen.width;s.height=screen.height;
        s.stride=s.width*4+(i==1?256:0);s.alloc=s.desc.len=s.stride*s.height;
        s.desc.physical+=0x2000000*i;
    }
    auto &first=surfaces[0];
    compose(&first);
    word(kRequestRect0,1);assert(!screen.validateSwap(&request));
    word(kRequestRect0,0);--first.alloc;assert(!screen.validateSwap(&request));++first.alloc;
    first.planes=1;assert(!screen.validateSwap(&request));first.planes=0;
    first.desc.len=UINT64_MAX;assert(!screen.validateSwap(&request));first.desc.len=first.alloc;
    compose(nullptr);
    word(kRequestMasks,0x80000000);word(kRequestMasks+4,0x80000000);word(kRequestMasks+8,0xff112233);
    assert(!screen.validateSwap(&request));
    model.submitted=7;
    queue(&first);
    assert(screen.pending && !model.maps && timers[1].scheduled && !portal.view().offers);
    if(is("timeout")) model.now+=500000000;
    else model.retired=7;
    if(is("no-map"))model.failMap=1;
    if(is("no-memory"))model.failPrepare=true;
    timers[1].fire();
    const bool failed=is("timeout") || is("no-map") || is("no-memory");
    if(failed) {
        assert(portal.broken() && !portal.view().offers && !model.complete && !first.desc.pins);
    } else {
        assert(first.desc.pins && !buffers);
        complete(&first);
        for(unsigned j=1;j<=30;++j) {
            auto *s=surfaces+j%5;
            queue(s);complete(s);
        }
        assert(!buffers && model.maps==31 && model.clears==28);
        queue(nullptr);complete(nullptr);
        assert(portal.view().blanks==1 && model.shown==7);
        if(is("1080") || low) {
            Surface rgb{};
            rgb.width=screen.width;rgb.height=screen.height;rgb.format=0x52476841u;
            rgb.stride=rgb.width*8;
            rgb.desc.view.len=rgb.alloc=rgb.desc.len=rgb.stride*rgb.height;
            rgb.desc.view.base=calloc(1,rgb.alloc);
            for(unsigned i=0;i<4;++i) {
                static_cast<uint64_t *>(rgb.desc.view.base)[0]=i%2 ? 0x3c0000000000ull : 0x3c00;
                queue(&rgb);complete(&rgb,true);
                assert(static_cast<uint32_t *>(copies[i%2].view.base)[0]==(i%2?0xff0000ff:0xffff0000));
            }
            rgb.format=0x42475241u;rgb.stride=rgb.width*4+8;
            queue(&rgb);complete(&rgb,true);
            assert(model.flush==5 && buffers==2 && !rgb.desc.pins && rgb.desc.view.refs==1);
            free(rgb.desc.view.base);
            queue(&first);complete(&first);
        }
        if(is("power")) {assert(!screen.setPowerState(0,&provider));assert(portal.broken());}
        if(is("clock")) {sleeping=1;queue(surfaces+3);assert(portal.broken());}
        if(is("retain") || is("quiesce")) {queue(surfaces+2);offered();}
    }
    const auto old=model.clears;
    if(is("stopped")) {
        screen.stop(&provider);
        assert(portal.broken() && !nx_external_signal(&screen) && model.clears==old);
        portal.suspend();portal.finish(true);
        model.shown=0;screen.free();assert(!first.desc.pins);return 0;
    }
    portal.suspend();edge();assert(model.clears==old);
    if(!is("retain"))model.shown=model.ready=0;
    if(is("unmap"))model.failUnmap=1;
    portal.finish(!is("retain"));edge();
    assert(portal.view().detached && model.disconnect==2 && !native_external_display_active);
    assert(!screen.pending && !screen.validateSwap(&request));
    screen.stop(&provider);assert(!loop.sources && !nx_external_signal(&screen));
    screen.free();
    if(is("retain"))assert(model.clears==old && first.desc.pins && surfaces[2].desc.pins);
    else if(is("unmap"))assert(model.clears==old+3 && first.desc.pins);
    else {
        for(const auto &s:surfaces)assert(!s.desc.pins && s.refs==1 && s.desc.refs==1);
        for(unsigned j=0;j<buffers;++j) {
            assert(!copies[j].pins && !copies[j].refs);free(copies[j].view.base);
        }
        assert(model.maps==model.clears);
    }
}
