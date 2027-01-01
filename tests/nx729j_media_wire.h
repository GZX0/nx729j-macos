// Independent xHC model for a powered 4/8-port SS hub with a single
// removable LUN. Decode real doorbells, TRBs, contexts and SCSI data.
#pragma once
#include "nx729j_bot_fixture.h"
struct MediaWire {
    worker_xhc::Bus &b;
    const char *mode;
    Stick drive{};
    unsigned first=0x50f0,second=0x18800,rx=0x19000,tx=0x1a000;
    unsigned cmd=0x3030,depth=0,hub=0,config=0,resets=0,disables=0;
    unsigned parent,child,count,events=0,latch=0x10000;
    bool configured=false,hubCmd=false,reset=false;
    bool is(const char *s) const {return strstr(mode,s);}
    explicit MediaWire(worker_xhc::Bus &bus,const char *str):b(bus),mode(str),
        parent(b.speed),child(is("-slow")?4:b.speed),count(is("-max")?8:4) {
        if (is("-wait") || is("-max")) drive.attentions=2;
        if (is("-badfile")) drive.fault=Stick::Data;
        if (is("-fatter")) {drive.disk.wide=false;drive.disk.spc=16;}
        if (is("-nocap")) drive.fault=Stick::Capacity;
        if (is("-stale")) drive.disk.bad=Fixture::StaleChain;
    }
    void command() {
        const auto m=b.mem;
        const unsigned off=cmd,word=m.get(cmd+12),type=(word>>10)&63;
        cmd+=16;
        const bool release=word&512;
        unsigned id=word>>24;
        assert(!m.get(off+4) && !m.get(off+8) && (word&1));
        const auto s=b.stride, start=0x1000+s;
        if (type==9) {
            assert(!id && !release && ((word>>16)&31)==7 && !m.get(off) && resets==1 && !latch);
            assert(hubCmd && depth==1 && hub==3 && !m.get(16) && !m.get(20));
            id=2;
        } else if (type==10) {
            assert(id==2-disables && !m.get(off) && !config && (id==2 || !hub));
            ++disables;
        } else if (release) {
            assert(type==12 && !m.get(off) && !config);
            const auto target=id==1?0x2000:0x18000;
            assert((id==1 && !hub && disables==1) || (id==2 && hub && !disables));
            for (unsigned x=2;x<32;++x) b.mem.put(target+x*s,0);
            b.mem.put(target,(1u<<27)|((id==1?parent:child)<<20)|(id==1?0u:3u));
            b.mem.put(target+12,0x10000000|id);
        } else {
            assert(m.get(off)==0x90001000 && !m.get(0x1000));
            unsigned mask=m.get(0x1004);
            const unsigned dst=id==1?0x2000:0x18000;
            assert(m.get(8*id)==0x90000000+dst && !m.get(8*id+4));
            if (type==11) {
                assert(id==2 && mask==3 && m.get(start)==((1u<<27)|(child<<20)|3));
                assert(m.get(start+4)==b.root<<16 && !m.get(start+8));
                const auto ep=start+s;
                assert(m.get(ep+4)==0x02000026 && m.get(ep+8)==0x90018801);
            } else if (id==1 && mask==1) {
                assert(type==12 && depth && !hubCmd && hub==3);
                assert(m.get(start)==((3u<<27)|(1u<<26)|(parent<<20)));
                assert(m.get(start+4)==((count<<24)|(b.root<<16)));
                hubCmd=true;
            } else if (id==1) {
                assert(!hub && type==12 && mask==9);
                assert(m.get(start+3*s+8)==0x90006401);
            } else {
                assert(id==2 && type==12 && mask==25 && !configured && !config);
                assert(m.get(start)==((4u<<27)|(child<<20)|3) && m.get(start+4)==b.root<<16);
                assert(m.get(start+3*s+4)==0x04000736 && m.get(start+4*s+4)==0x04000f16);
                assert(m.get(start+3*s+8)==0x90019001 && m.get(start+4*s+8)==0x9001a001);
                assert(m.get(start+3*s+16)==1024 && m.get(start+4*s+16)==1024);
                configured=true;
            }
            for (unsigned j=0;j<32;++j) if (mask&(1u<<j)) {
                for (unsigned k=0;k<s;k+=4)
                    b.mem.put(dst+s*j+k,m.get(start+s*j+k)|unsigned(j && !k));
            }
            b.mem.put(dst+12,(type==11?0x10000000:0x18000000)|id);
            if (is("-wrongctx") && configured) b.mem.put(dst+3*s+8,0x9001a001);
            if (is("-addr") && type==11) b.mem.put(dst+12,0x10000001);
        }
        if (is("-wrongslot") && type==9) id=1;
        b.push(0x90000000u+off,0,0x01000000,(id<<24)|0x8401);
    }
    void hubControl(unsigned q,unsigned idx,unsigned n) {
        auto *p=data+0x6000;
        if (q==0x880) {assert(!idx && n==1);p[0]=uint8_t(hub);}
        else if (q==0x80) {assert(!idx && n==2);p[0]=is("-supply")?0:1;}
        else if (q==0x30900 || q==0x900) {
            assert(!idx && !n && (hub?disables==1:q==0x30900));
            hub=q>>16;
        } else if (q==0x2a0006a0) {
            assert(hub==3 && !idx && n==12);
            const uint8_t desc[]={12,42,uint8_t(count),5,0,2,80,4,55,0,0,0};
            memcpy(p,desc,12);
            p[3]=is("-compound")?5:is("-unsafe")?17:1;
        } else if (q==0xc20) {
            assert(!idx && !n && hub==3 && !depth++);
        } else if (q==0xa0) {
            assert(n==4 && hub==3 && !idx);
            if (drive.tag>=6 && is("-overcurrent")) p[0]=2;
        } else if (q==0x40323) {
            assert(idx==3 && !n && hub==3 && !latch && depth && !resets++);
            reset=true;
        } else if (q==0x100123 || q==0x140123) {
            assert(!n && idx==3 && depth && q==((latch==0x10000)?0x100123:0x140123));
            latch=0;
        } else {
            assert(depth && hubCmd && idx && idx<=count);
            assert(parent==5 ? q==0x200a3 && n==8 : q==0xa3 && n==4);
            unsigned state=0x2a0;
            if (idx==3 && !is("-empty")) {
                if (reset && !is("-hang")) {reset=false; latch=0x100000;}
                state=0x203|latch;
                if (reset) state=0x211;
                if (is("-repeat") && resets) state|=0x10000;
                if (is("-unplug") && drive.tag>=6) state=0x102a0;
                if (is("-voltage")) state|=8;
                if (is("-power")) state&=~512u;
                if (n==8) {
                    p[4]=uint8_t(is("-sid")?0x55:is("-asym")?0x94:child==5?0x99:0x44);
                    if (is("-x2")) p[5]=0x11;
                }
            }
            if (idx==4 && is("-two")) state=0x10203;
            b.mem.put(0x6000,state);
        }
    }
    void childControl(unsigned q,unsigned idx,unsigned n) {
        auto *p=data+0x6000;
        assert(idx==0 && resets==1 && !latch && hub==3);
        if (q==0x1000680) {
            assert(n==18);
            const uint8_t desc[]={18,1,16,3,0,0,0,9,0x09,0x12,1,0,0,0,0,0,0,1};
            memcpy(p,desc,sizeof desc);
            if (is("-disc")) p[4]=9;
        } else if (q==0x2000680) {
            assert(n==9 || n==44);
            uint8_t cfg[44];
            Stick::descriptor(cfg,is("-reverse"));
            if (is("-uasp")) cfg[16]=98;
            if (is("-budget")) cfg[8]=63;
            if (is("-stream")) cfg[28]=1;
            if (is("-maxep")) cfg[23]=2;
            memcpy(p,cfg,n);
        } else if (q==0xf000680) {
            assert(n==5 || n==50);
            uint8_t bos[50]{};
            worker_xhc::makeBos(bos);
            memcpy(p,bos,n);
            if (is("-childbos") && n==50) p[4]=2;
        } else if (q==0x880) {
            assert(n==1);p[0]=uint8_t(config);
        } else {
            assert(!n && configured && q==(config?0x900:0x10900));
            config=q>>16;
        }
    }
    void control(unsigned id) {
        auto &pos=id==1?first:second;
        const unsigned q=b.mem.get(pos),hi=b.mem.get(pos+4),n=hi>>16;
        assert(b.mem.get(pos+8)==8 && b.mem.get(pos+12)==(n?0x30841:0x841));
        if (n) assert(b.mem.get(pos+16)==0x90006000 && !b.mem.get(pos+20) &&
                      b.mem.get(pos+24)==n && b.mem.get(pos+28)==0x10c05);
        if (id==1) hubControl(q,hi&65535,n);
        else childControl(q,hi&65535,n);
        pos+=n?48:32;
        assert(b.mem.get(pos-4)==(n?0x1021:0x11021));
        b.push(0x90000000+pos-16,0,0x01000000,(id<<24)|0x18001);
    }
    void transfer(unsigned target) {
        assert(config==1 && configured && (target==3 || target==4));
        const bool input=target==3,contents=drive.response;
        unsigned &ptr=input?rx:tx;
        assert(b.mem.get(ptr+12)==(input?0x425u:0x421u) && !b.mem.get(ptr+4));
        const unsigned offset=input?(contents?0x1c000:0x1b040):0x1b000;
        assert(b.mem.get(ptr)==0x90000000u+offset && (b.mem.get(ptr+8)&0xfffe0000)==0);
        const unsigned n=b.mem.get(ptr+8);
        if (!input) drive.begin(data+offset,n);
        else {
            for (unsigned i=0;i<n;++i) assert(!data[offset+i]);
            drive.in(data+offset,n);
            if (is("-tag") && !contents && drive.tag==6) data[offset+4]^=1;
        }
        const bool inject=input && contents && drive.tag==6;
        if (inject && is("-line")) b.reg(b.selected)|=1u<<17;
        if (inject && is("-hot")) word(0x88e9c14)=64;
        if (inject && is("-timeout")) return;
        const auto end=ptr;
        ptr+=16;
        b.push(0x90000000+end-(inject && is("-previous")?16:0),0,
               inject && is("-short")?0xd000001:inject && is("-residue")?0x1000001:0x1000000,
               0x02008001|((inject && is("-pipe")?4:target)<<16));
    }
    void write(unsigned off,unsigned v) {
        if (off==b.db || off==b.db+4 || off==b.db+8) {
            if (b.bells>=8) {
                assert(b.running && ++b.bells<255);
                if (off==b.db) {assert(!v);command();}
                else if (v==1) control((off-b.db)/4);
                else {assert(off==b.db+8);transfer(v);}
                ++events;
                return;
            }
        }
        assert(b.store32(off,v));
        if (off==b.db+4 && b.bells==4) b.mem.put(0x6008,0x55010042);
    }
};
static MediaWire *mediaWire;
