// Independent sector source for read-only NX729J marker tests.
// A sparse FAT16 or FAT32 layout, not a path to an actual device.
#pragma once
#include <assert.h>
#include <string.h>
#include <stdint.h>
struct Fixture {
    enum Failure { Good, BadSignature, WrongBps, InvalidSpc, Overflow, InvalidRoot, BadCount,
        ZeroFat, TinyFat, FatCopies, Mask, BadVersion, WideSmall, Duplicate, Missing, BadName,
        Long, Folder, WrongSize, Empty, OutOfBounds, Overlap, Gap, Cycle, Truncated, Disagree,
        BadTail, EndTooLate, WrongData, StaleHeader, StaleRoot, StaleChain, Count };
    static constexpr unsigned limit=0x01000000;
    bool wide=true, mbr=true;
    unsigned spc=8, first=120;
    unsigned failRead=0, calls=0, payload=0, heads=0;
    Failure bad=Good;
    unsigned base() const {return mbr?2048:0;}
    unsigned reserved() const {return wide?32:1;}
    unsigned span() const {return wide?1024:128;}
    unsigned root() const {return base()+reserved()+2*span();}
    unsigned data() const {return root()+(wide?0:32);}
    unsigned file() const {return data()+(first-2)*spc;}
    unsigned dir() const {return root()+(wide?spc:0);}
    static void set(uint8_t *p,unsigned value,unsigned n=4) {
        for (unsigned i=0;i<n;++i) p[i]=uint8_t(value>>(8*i));
    }
    bool fill(uint8_t *p,unsigned lba,unsigned n) {
        assert(p && n && n<=32 && lba<limit && n<=limit-lba);
        memset(p,0,n*512);
        if (++calls==failRead) return false;
        unsigned total=data()-base()+spc*(wide?120000:30000);
        if (!lba) {
            ++heads;
            if (mbr) {
                assert(n==1);
                p[450]=wide?12:6;
                set(p+454,base());set(p+458,total);
                set(p+510,0xaa55,2);
                return true;
            }
        }
        if (lba==base()) {
            assert(n==1);
            p[0]=0xeb;p[1]=0x58;p[2]=0x90;
            set(p+11,bad==WrongBps?4096:512,2); p[13]=uint8_t(bad==InvalidSpc?3:spc);
            set(p+14,reserved(),2);p[16]=bad==FatCopies?3:2;
            if (!wide || bad==InvalidRoot) set(p+17,512,2);
            if (bad==BadCount) set(p+19,42,2);
            p[21]=0xf8;
            set(p+28,base());
            set(p+32,bad==Overflow?UINT32_MAX:bad==WideSmall?8192:total);
            if (bad==StaleHeader && heads>1) set(p+32,total-1);
            set(p+(wide?36:22),bad==ZeroFat?0:bad==TinyFat?1:span(),wide?4:2);
            if (bad==Mask) set(p+40,128,2);
            if (bad==BadVersion) set(p+42,0x100,2);
            set(p+44,3);
            set(p+510,bad==BadSignature?0:0xaa55,2);
            return true;
        }
        if (lba==dir()) {
            assert(n==(wide && spc<8?spc:8));
            p[0]='V';p[11]=8;
            if (bad==Long) p[11]=15;
            if (bad==Missing || (bad==StaleRoot && heads>1)) return true;
            p+=32;
            memcpy(p,"NX729J  BIN",11);
            if (bad==BadName) p[9]='M';
            p[11]=bad==Folder?0x10:0x20;
            auto f=bad==Empty?0:bad==OutOfBounds?0x0fffffefu:bad==Overlap?3:first;
            set(p+20,f>>16,2);set(p+26,f&65535,2);
            set(p+28,bad==WrongSize?65535:65536);
            if (bad==Duplicate) memcpy(p+32,p,32);
            return true;
        }
        const auto bytes=wide?4u:2u, start=first*bytes/512;
        const unsigned sector=base()+reserved()+start;
        if (lba==sector || lba==sector+span()) {
            const unsigned count=128/spc;
            const unsigned initial=first*bytes%512;
            assert(n<=2 && n*512>=count*bytes+initial);
            for (unsigned j=0;j<count;++j) {
                const bool end=j+1==count;
                unsigned link=end?0xffffffffu:first+j+1;
                if (!j && bad==Gap) link=first+2;
                if (!j && bad==Truncated) link=0xffffffffu;
                if (!j && bad==Cycle) link=first;
                if (bad==Disagree && lba!=sector) link=0;
                if (end && bad==BadTail) link=0x0ffffff7;
                if (end && bad==EndTooLate) link=first+count;
                if (bad==StaleChain && heads>1) link=0;
                set(p+initial+j*bytes,link,bytes);
            }
            return true;
        }
        assert(lba==file()+payload && n==32 && payload<128);
        for (unsigned k=0;k<n;++k) for (unsigned j=0;j<512;++j)
            p[512*k+j]=uint8_t((j*73+j/8+j/256*37+41)^((k+payload)*157));
        payload+=n;
        if (bad==WrongData && payload==128) p[16383]^=1;
        return true;
    }
};
