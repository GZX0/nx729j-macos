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
int main() {capabilities(); modes();}
