// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "nx729j_usb_fixture.h"

// Runtime domain. Keep the synthetic WCN, UFS and QUP routes active
// throughout all three publication phases and through final HCHalted.
// Every write is checked against the chosen free bank and slot.
struct HostWire {
    static constexpr unsigned bank=3, cb=0x83000;
    inline static uint32_t words[0xd0000/4];
    inline static unsigned writes, reads, failStore, failLoad, waits, maps, locks, frees;
    inline static bool locked, unavailable, busy, timeout, lose, idle, changed, denied, badPage;
    inline static bool corrupt, tbi;
    static uint32_t &reg(unsigned addr) {
        assert(!(addr&3) && addr<sizeof words);
        return words[addr/4];
    }
    static void reset() {
        for (auto &w:words) w=0;
        writes=reads=failStore=failLoad=waits=maps=locks=frees=0;
        locked=unavailable=busy=timeout=lose=changed=denied=badPage=corrupt=tbi=false;
        idle=true;
        reg(0)=0x2a0406;
        reg(0x20)=0x4c017e69; reg(0x24)=0x60000046; reg(0x28)=0x5111;
        reg(0x800)=0x80001401; reg(0xc00)=1;
        reg(0x1004)=0x1f301; reg(0x1804)=1;
        reg(0x81000)=0x27; reg(0x81024)=0x10008;
        reg(0x808)=0x80000060; reg(0xc08)=68;
        reg(0x80c)=0x80000081; reg(0xc0c)=69;
        reg(0x1000+68*4)=reg(0x1000+69*4)=0x10000;
        reg(0x1800+68*4)=reg(0x1800+69*4)=1;
        reg(0xc04)=2u<<16; reg(cb)=0x80000002;
        reg(cb+0x58)=0x400; // reset Format, no fault
    }
    bool prepare() { ++maps; return !unavailable; }
    bool lock() { assert(!locked); ++locks; locked=!busy; return locked; }
    void releaseLock() { assert(locked); locked=false; }
    void discard() { assert(!locked && !writes); ++frees; }
    void delay() { assert(locked && ++waits<=1000); }
    Window window() const { return ::window; }
    bool page(const void *p,Page &out) {
        const uintptr_t a=uintptr_t(p)-uintptr_t(data), b=uintptr_t(p)-uintptr_t(tables);
        assert((a<kBytes || b<kTableBytes) && !(a&4095));
        out={a<kBytes?dataPa+a:rootPa+b,true,true,!badPage};
        return true;
    }
    bool cleanTables() {
        assert(locked && !writes);
        if (changed) reg(0x804)=0x80000040;
        if (corrupt) tables[1024+28]^=4096;
        return true;
    }
    bool load(unsigned off,uint32_t &word) {
        assert(locked && off<0xc6000);
        word=reg(off);
        if (off==cb+0x7f4 && writes==13 && (timeout || waits<2)) word=1;
        return ++reads!=failLoad;
    }
    bool store(unsigned off,uint32_t word) {
        const unsigned allowed[]={cb,0x180c,0x100c,cb+0x10,cb+0x30,cb+0x20,cb+0x24,
            cb+0x28,cb+0x2c,cb+0x38,cb+0x3c,cb+0x618,cb+0x7f0,cb,0xc04,0x804};
        const unsigned values[]={0,1,0x1f302,0x38001,0x80a03020,uint32_t(rootPa),
            0x20008,0,0,0xff44,0,0,0,0xc01027,bank,0x80000040};
        assert(locked && !denied && idle && writes<16 && off==allowed[writes] && word==values[writes]);
        reg(off)=word;
        if (off==cb && word && tbi) reg(off)=0x27;
        if (off==cb+0x10 && tbi) reg(off)=0x38061;
        if (off==cb+0x618 && lose) denied=true;
        return ++writes!=failStore;
    }
};
