// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include "NxDpMode.h"

namespace {
using namespace nx_dp_mode;
void checksum(uint8_t *x) {
    x[127]=0;
    for(unsigned i=0;i<127;++i) x[127]=uint8_t(x[127]-x[i]);
}
void capabilities() {
    uint8_t d[16]={0x14,30,0xc4,0x80};
    ShengDpDpcdCaps c{};
    for(unsigned i=0;i<256;++i) {
        d[2]=uint8_t(i);
        assert(caps(d,c)==lanes(i&31));
    }
    d[2]=0xc4;
    for(unsigned i=0;i<256;++i) {
        d[1]=uint8_t(i);
        assert(caps(d,c)==(i==6 || i==10 || i==20 || i==30));
    }
    assert(!c.max_lanes && !c.max_link_rate_khz);
}
void hdmi() {
    uint8_t image[512]={0,255,255,255,255,255,255,0};
    image[18]=1; image[19]=4; image[20]=0x82; image[126]=1; checksum(image);
    uint8_t *x=image+128;
    uint8_t cta[]={2,3,17,0,0x44,97,95,16,4,0x67,0x03,0x0c,0x00,0x10,0x00,0x00,33};
    memcpy(x,cta,sizeof cta);
    ShengDpEdidInfo e{};
    auto best=[&](unsigned clock) {
        checksum(x);
        assert(parse(image,256,e) && e.valid);
        for(unsigned i=0;i<e.mode_count;++i) assert(e.modes[i].pixel_clock_khz<=(clock==135000 ? 148500u : clock));
        ShengDpTiming m{};
        assert(pick(e,4,810000,m) && m.pixel_clock_khz==clock);
    };
    best(148500);
    x[16]=0; best(148500);
    x[16]=15; best(74250);
    x[16]=60; best(297000);
    x[16]=120; best(297000); // port clock alone cannot enable scrambling
    x[16]=60;
    const uint8_t forum[]={0x67,0xd8,0x5d,0xc4,1,120,0x80,0};
    memcpy(x+17,forum,sizeof forum);
    x[2]=25;
    best(594000);
    x[23]=0; best(297000);
    x[23]=0x80; x[22]=118; best(297000);
    x[22]=119; best(594000);
    x[17]=0xe7; x[18]=0x79; x[19]=0; x[20]=0;
    best(594000); // HF-SCDB
    x[2]=33; memcpy(x+25,forum,sizeof forum); checksum(x);
    assert(!parse(image,256,e) && !e.valid); // conflicting declarations
    x[2]=24; x[17]=0xe6; checksum(x);
    assert(!parse(image,256,e) && !e.valid); // short HF-SCDB
    x[2]=8; x[3]=0x40; x[4]=0x44; checksum(x);
    assert(!parse(image,256,e) && !e.valid && !e.audio_supported && !e.mode_count);
    // DTD, 1920x1080@60 with the same nominal refresh as VIC 16.
    const uint8_t dtd[]={0x02,0x3a,0x80,0x18,0x71,0x38,0x2d,0x40,88,44,0x45,0,0,0,0,0,0,0x1e};
    memcpy(image+54,dtd,sizeof dtd); checksum(image);
    assert(!parse(image,256,e) && !e.valid); // cannot rescue a broken extension
    memset(x,0,128); memcpy(x,cta,sizeof cta);
    best(148500); assert(e.mode_count==2 && e.modes[0].preferred);
    // Distinct lower-clock 1080p60 DTD must coexist with VIC 16.
    image[54]=0xbc; image[55]=0x34; // 135 MHz
    image[57]=80; image[58]=0x70; image[62]=16; image[63]=32; checksum(image);
    best(135000); assert(e.mode_count==3);
    image[71]=0x9e; checksum(image); best(148500); assert(!e.modes[0].preferred);
    image[71]=0x3e; checksum(image); best(148500); assert(!e.modes[0].preferred);
    image[71]=0x1e; checksum(image);
    // Lower clock cap also limits preferred base-block DTDs.
    x[16]=20; best(74250); assert(e.mode_count==1);
    assert(!parse(image,128,e) && !e.valid);
    assert(!parse(image,384,e) && !e.valid);
    uint8_t raw[512]{};
    auto run=[&](unsigned fault,unsigned reads,unsigned length) {
        unsigned count=0;
        const unsigned n=readEdid(raw,e,[&](unsigned b,uint8_t *dst){
            assert(b==count++ && b<4);
            memcpy(dst,image+b*128,128);
            return b!=fault;
        });
        assert(n==length && count==reads);
        if (!n) {
            for (uint8_t v:raw) assert(!v);
            assert(!e.valid && !e.mode_count);
        } else assert(e.valid && !memcmp(raw,image,n));
    };
    run(9,2,256);
    memset(x,0,384);
    const uint8_t overrideCount[]={2,3,9,0,0xe2,0x78,3,0x41,16};
    memcpy(x,overrideCount,sizeof overrideCount); checksum(x);
    for(unsigned i=1;i<=2;++i) { x[128*i]=2; x[128*i+1]=3; checksum(x+128*i); }
    run(9,4,512);
    for(unsigned i=0;i<4;++i) run(i,i+1,0);
    x[256]^=1; run(9,4,0); x[256]^=1;
    x[6]=4; checksum(x); run(9,2,0);
    image[126]=7; checksum(image); x[6]=1; checksum(x); run(9,2,256);
    x[6]=0; checksum(x); run(9,2,0);
    // Saturating mode list, high-priority entries arrive last.
    e={}; e.valid=1;
    for (const auto &c:codes) if (c.timing.pixel_clock_khz>90000) video(e,c.vic);
    assert(e.mode_count==SHENG_DP_MAX_MODES);
    video(e,4); video(e,0x90); video(e,2);
    ShengDpTiming m{};
    assert(pick(e,1,162000,m) && m.pixel_clock_khz==27000);
    assert(pick(e,4,810000,m) && m.preferred && m.h_active==1920);
    // For every fallback rate, independent of the order in the VDB,
    // the winning pixel throughput must match an unbounded search.
    const unsigned size=sizeof(codes)/sizeof(*codes);
    const unsigned rates[]={162000,270000,540000,810000};
    auto pixels=[](const ShengDpTiming &t) {return uint64_t(t.h_active)*t.v_active*t.refresh_hz;};
    for (unsigned start=0;start<size;++start) {
        e={}; e.valid=1;
        for (unsigned i=0;i<size;++i) video(e,codes[(start+i)%size].vic);
        for (unsigned n=1;n<=4;n*=2) for (auto r:rates) {
            uint64_t best=0;
            for (const auto &c:codes)
                if (fits(c.timing,n,r) && pixels(c.timing)>best) best=pixels(c.timing);
            assert(pick(e,n,r,m) && pixels(m)==best);
        }
    }
}

void aux() {
    Pending pending{};
    pending.announce(); pending.announce();
    assert(!pending.quiet()); pending.applied(); assert(!pending.quiet());
    pending.applied(); assert(pending.quiet());
    for (unsigned block=0;block<4;++block) {
        uint8_t expected[128]{},out[128]{};
        for (unsigned i=0;i<127;++i) expected[i]=uint8_t(i+block+1);
        checksum(expected);
        // Each successful 16-byte chunk reissues its offset. Segments
        // are selected only for the second pair of blocks.
        const unsigned width=block<2?2:3,good=8*width;
        auto run=[&](unsigned fault,int code,unsigned unplug,unsigned defers,bool corrupt=false) {
            unsigned step=0,off=0,calls=0,sleeps=0;
            auto transfer=[&](bool read,unsigned addr,uint8_t *data,unsigned n,bool hold) {
                assert(calls<unplug && off<128 && step<width);
                if (step==0 && width==3) assert(!read && addr==0x30 && n==1 && *data==1 && hold);
                else if (step==width-2) assert(!read && addr==0x50 && n==1 && *data==128*(block&1)+off && hold);
                else assert(read && addr==0x50 && n==16 && !hold);
                if (++calls==fault || calls<=defers) {
                    if (read) memset(data,0x55,n);
                    step=0;
                    return code;
                }
                if (read) {
                    memcpy(data,expected+off,16);
                    off+=16;
                    if (corrupt && off==128) data[1]^=1;
                }
                step=(step+1)%width;
                return int(n);
            };
            memset(out,0x77,sizeof out);
            const bool ok=eddc(block,out,transfer,[&]{return calls<unplug;},[&]{++sleeps;});
            if (ok) assert(off==128 && !memcmp(out,expected,128));
            else for(auto v:out) assert(!v);
            assert(calls<=good+7*width && sleeps<=7);
            return ok;
        };
        assert(run(0,0,99,0) && run(0,-2,99,7));
        assert(!run(0,-2,99,8) && !run(0,0,99,0,true) && !run(0,0,0,0));
        for (unsigned i=1;i<=good;++i) {
            assert(run(i,-2,99,0));
            assert(!run(i,-1,99,0) && !run(i,-3,99,0) && !run(i,0,99,0));
            assert(!run(0,0,i,0));
            if (!(i%width)) assert(!run(i,1,99,0));
        }
    }
}

void downstream() {
    uint8_t base[16]={0x12,10,0x82},extended[16]={0x14,30,0xc4,0x80,0,0x15,1,1};
    base[14]=0x80;
    uint8_t raw[512]{},dpcd[16]{},port[60]={3,120},status=1;
    uint8_t monitor[256]={0,255,255,255,255,255,255,0};
    monitor[18]=1;monitor[19]=4;monitor[20]=0x82;monitor[126]=1;checksum(monitor);
    uint8_t cta[]={2,3,17,0,0x44,97,95,16,4,0x67,0xd8,0x5d,0xc4,1,120,0x80,0};
    memcpy(monitor+128,cta,sizeof cta); checksum(monitor+128);
    ShengDpStatusSnapshot s{};
    unsigned calls=0;
    auto run=[&](unsigned fail=0,unsigned swap=0,unsigned stop=100) {
        calls=0;
        auto cap=[&](unsigned addr,uint8_t *data,unsigned n) {
            assert(n<=16 && calls<stop);
            if (addr==0 || addr==0x2200) {
                assert(n==15); memcpy(data,addr?extended:base,n);
            } else if (addr==0x200) {
                assert(n==1 && (((base[14]&128) && extended[0]>=base[0] ? extended[5] : base[5])&1)); *data=status;
            } else {
                assert(addr>=0x80 && addr+n<=0x80+sizeof port && !((addr-0x80)%16));
                memcpy(data,port+(addr-0x80),n);
            }
            if (++calls==swap) data[0]^=1;
            return calls!=fail;
        };
        auto edid=[&](unsigned b,uint8_t *data) {
            assert(b<2 && calls<stop);
            memcpy(data,monitor+128*b,128);
            if (++calls==swap) { data[12]^=2; checksum(data); }
            return calls!=fail;
        };
        const bool ok=discover(s,dpcd,raw,cap,edid,[&]{return calls<stop;});
        if (!ok) {
            assert(!s.edid_bytes && !s.edid.valid && !s.edid.mode_count && !s.dpcd_ok &&
                   !s.dpcd.max_lanes && !s.sink_count);
            for(auto v:raw) assert(!v);
            for(auto v:dpcd) assert(!v);
            return 0u;
        }
        assert(s.edid_bytes==256 && !memcmp(raw,monitor,256) && s.dpcd_ok);
        if (s.dpcd.downstream_present) assert(s.sink_count==1);
        ShengDpTiming m{};
        assert(pick(s.edid,s.dpcd.max_lanes,s.dpcd.max_link_rate_khz,m));
        return m.pixel_clock_khz;
    };
    assert(run()==297000 && calls==12 && dpcd[1]==30 && s.dpcd.max_lanes==4);
    for(unsigned i=1;i<=12;++i) {
        assert(!run(i) && calls==i);
        assert(!run(0,0,i) && calls==i);
        assert(!run(0,i));
    }
    assert(!run(0,0,0) && !calls);
    for(unsigned i=0;i<256;++i) {
        status=uint8_t(i);
        assert(bool(run())==(i==1 || i==65)); // sink count bit 6 is bit 7 on the wire
    }
    status=1;
    for(unsigned n=0;n<=15;++n) {
        extended[7]=n;
        for(unsigned i=0;i<n;++i) {port[4*i]=3;port[4*i+1]=240;}
        assert(run()==(n?594000u:148500u));
        if (n) {
            port[(n-1)*4+1]=66; assert(run()==148500);
            port[(n-1)*4+1]=0; assert(!run());
            port[(n-1)*4]=4; assert(!run());
        }
    }
    extended[7]=1;
    extended[5]=5;port[0]=3;assert(run()==297000);
    port[0]=2;assert(run()==148500);
    port[0]=5;assert(run()==297000);
    monitor[20]=0x85;checksum(monitor);assert(run()==594000);
    extended[5]=0; assert(run()==594000 && calls==8);
    extended[0]=0x11;assert(run()==148500 && dpcd[0]==0x12 && dpcd[1]==10);
    extended[0]=0x14;extended[14]=5;assert(!run());
    extended[14]=0;extended[0]=0x20;extended[6]=2;assert(!run()); // no 8b/10b
    extended[6]=3;assert(run()==594000);
    base[14]=0;assert(run()==148500 && calls==6);
    base[0]=0x10;base[5]=5;assert(run()==148500 && calls==8);
    base[0]=0x19;assert(!run());
}

void modes() {
    unsigned total=0;
    for(const auto &e:codes) {
        assert(programmable(e.timing));
        const auto &m=e.timing;
        uint32_t denominator=(m.h_active+m.h_blank)*(m.v_active+m.v_blank);
        assert((m.pixel_clock_khz*1000+denominator/2)/denominator==m.refresh_hz);
        total+=e.alternate ? 2 : 1;
        assert(e.vic!=e.alternate);
    }
    assert(total==69);
    for(unsigned i=0;i<256;++i) {
        ShengDpEdidInfo e{};
        video(e,i);
        if(i>=193 || i==128 || !i) assert(!e.mode_count);
        if(e.mode_count) {
            assert(e.mode_count==1);
            assert(e.modes[0].preferred==(i>128 && i<=192));
            assert(programmable(e.modes[0]));
        }
    }
    uint8_t raw[256]={0,255,255,255,255,255,255,0};
    raw[18]=1; raw[19]=4;
    checksum(raw);
    ShengDpEdidInfo e{};
    assert(sheng_dp_edid_parse(raw,128,&e) && e.mode_count==1); // default tablet policy
    assert(!parse(raw,128,e) && e.mode_count==0);
    assert(!parse(raw,256,e) && !e.valid);
    raw[126]=1; checksum(raw);
    uint8_t *x=raw+128;
    x[0]=2; x[1]=3; x[2]=8; x[4]=0x43; x[5]=97; x[6]=16; x[7]=4;
    checksum(x);
    assert(parse(raw,sizeof raw,e) && e.valid && e.mode_count==3);
    assert(e.modes[0].pixel_clock_khz==594000 && e.modes[0].h_active==3840);
    assert(e.modes[1].pixel_clock_khz==148500 && e.modes[2].pixel_clock_khz==74250);
    ShengDpTiming m{};
    assert(pick(e,4,540000,m) && m.h_active==3840);
    assert(pick(e,2,540000,m) && m.h_active==1920);
    assert(pick(e,2,270000,m) && m.h_active==1920);
    assert(pick(e,2,162000,m) && m.h_active==1280);
    assert(!pick(e,1,162000,m) && !m.h_active);
    assert(!pick(e,3,810000,m) && !pick(e,2,800000,m));
    ShengDpDpcdCaps sink{}; sink.max_lanes=4; sink.max_link_rate_khz=540000;
    unsigned attempts=0;
    assert(train(e,sink,false,16,[&](unsigned r,unsigned n) {
        ++attempts; assert(n<=2 && r<=540000);
        return r==162000;
    },m));
    assert(attempts==3 && m.h_active==1280);
    attempts=0;
    assert(train(e,sink,true,16,[&](unsigned r,unsigned n) {
        ++attempts; assert(n<=4 && r<=540000); return n==2 && r==270000;
    },m) && m.h_active==1920 && attempts==4);
    assert(advertised(e,m));
    ++m.h_sync_width;
    assert(!advertised(e,m) && !programmable(m));
    x[6]=0x90; checksum(x); // Native VIC16
    assert(parse(raw,sizeof raw,e) && pick(e,4,810000,m) && m.h_active==1920 && m.preferred);
    assert(pick(e,4,810000,m,0) && m.h_active==3840);
    x[7]=16; checksum(x);
    assert(parse(raw,sizeof raw,e) && e.mode_count==2);
    x[4]=0x44; checksum(x);
    assert(!parse(raw,sizeof raw,e)); // SVD bytes would run into DTD
    x[4]=0xe3; x[5]=0x0e; x[6]=97; x[7]=96; checksum(x);
    assert(!parse(raw,sizeof raw,e)); // 4:2:0-only block
    x[4]=0x43;
    assert(!parse(raw,sizeof raw,e)); // corrupt extension checksum
    checksum(x); x[2]=8;
    for(unsigned i=0;i<256;++i) for(unsigned p=0;p<256;++p) {
        x[2]=uint8_t(i); x[4]=uint8_t(p); checksum(x);
        (void)parse(raw,sizeof raw,e);
        assert(e.mode_count<=SHENG_DP_MAX_MODES);
        for(unsigned j=0;j<e.mode_count;++j) assert(programmable(e.modes[j]));
    }
}
}
int main() {capabilities(); modes(); hdmi(); aux(); downstream();}
