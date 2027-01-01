#pragma once
#include "nx729j_fat_fixture.h"
struct Stick {
    Fixture disk{};
    // Issue exactly one valid CBW, optional IN data then one IN CSW.
    unsigned tag=0, op=0, count=0, lba=0, attentions=0, tur=0;
    bool pending=false, response=false;
    enum Fault { None, Type, Class, NotReady, Block, Capacity, Small, Data };
    Fault fault=None;
    static void big(uint8_t *p,unsigned v) {
        for (unsigned i=0;i<4;++i) p[i]=uint8_t(v>>(24-8*i));
    }
    void begin(const uint8_t *p,unsigned n) {
        assert(!pending && !response && n==31 && !memcmp(p,"USBC",4));
        assert(p[4]==++tag && tag<=24 && !p[5] && !p[6] && !p[7]);
        count=p[8]+256u*p[9];
        assert(!p[10] && !p[11] && p[12]==128 && !p[13]);
        op=p[15];
        const unsigned bytes=op==0x12?36:op==3?18:op==0x25?8:0;
        assert(op==0x12 || op==0 || op==3 || op==0x25 || op==0x28);
        assert(p[14]==((op==0x25 || op==0x28)?10:6));
        assert(!p[16]);
        if (op==0x28) {
            assert(count && count%512==0 && count<=16384 && p[23]==count/512);
            lba=0;
            for (int i=17;i<=20;++i) lba=256*lba+p[i];
            assert(!p[21] && !p[22]);
        } else {
            assert(count==bytes && !p[17] && !p[18] && !p[20] && !p[21] && !p[22] && !p[23]);
            assert(p[19]==((op==0x12 || op==3)?bytes:0));
            if (!op) ++tur;
        }
        for (int i=24;i<31;++i) assert(!p[i]);
        pending=true;response=count>0;
    }
    void in(uint8_t *p,unsigned n) {
        assert(pending && n>0 && n<=16384);
        memset(p,0,n);
        if (!response) {
            assert(n==13);
            memcpy(p,"USBS",4);p[4]=uint8_t(tag);
            if (!op && tur<=attentions) p[12]=1;
            pending=false;
            return;
        }
        assert(n==count);
        response=false;
        switch (op) {
            case 0x12:
                p[0]=fault==Type?5:0; p[1]=128; p[3]=fault==Class?1:2; p[4]=31; break;
            case 3:
                p[0]=0x70; p[2]=fault==NotReady?3:6; p[7]=10; p[12]=0x28; break;
            case 0x25:
                big(p,fault==Capacity?0xffffffffu:fault==Small?63u:disk.limit-1);
                big(p+4,fault==Block?4096u:512u);break;
            case 0x28:
                if (fault==Data) disk.bad=Fixture::WrongData;
                assert(disk.fill(p,lba,n/512));break;
            default: assert(false);
        }
    }
    static void descriptor(uint8_t *p,bool invert=false) {
        const uint8_t config[44]={9,2,44,0,1,1,0,0x80,50, 9,4,0,0,2,8,6,80,0,
            7,5,0x81,2,0,4,0, 6,48,7,0,0,0, 7,5,2,2,0,4,0, 6,48,15,0,0,0};
        memcpy(p,config,sizeof config);
        if (invert) {
            memcpy(p+18,config+31,13);
            memcpy(p+31,config+18,13);
        }
    }
};
