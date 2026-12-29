// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J DTBO 14. Only TLMM GPIO_CFG and selected SM8550 GCC vote and
// CBCR fields. No serial engine, pin level, IRQ, DMA, rail or reset access.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdio.h>
#endif

namespace nx_pads {
// Order: QUP2 SE0 (SE8), I2C Hub 3, Hub 4, Hub 5. The last two serve
// the right and left motors, respectively. Both amplifiers use Hub 4.
constexpr unsigned pins[] = {56,57,22,23,4,5,6,7};
constexpr unsigned pages[] = {0x17000,0x1e000,0x23000,0x23100,0x23300,0x52000};
struct Field { unsigned page, offset, mask; };
constexpr unsigned offBit = 1u<<31;
// gcc-sm8550.c, branch off. Bits 0..4: QUP2 core, S AHB, M AHB, core
// 2x, SE0. Bits 5..9: Hub S AHB, core, SE3, SE4 and SE5. The first four
// are shared with UART14. Ignore changes on unrelated branches/votes.
constexpr Field gcc[] = {
    {5,0x10,0x1f}, {5,0x08,0xe180},
    {4,0xd4,offBit}, {4,0xd0,offBit}, {4,0xcc,offBit}, {2,0x04,offBit}, {1,0x04,offBit},
    {3,0x40,offBit}, {3,0x44,offBit}, {0,0x58,offBit}, {0,0x74,offBit}, {0,0x90,offBit}
};
constexpr unsigned nPins=sizeof pins/sizeof *pins, nPages=sizeof pages/sizeof *pages;
constexpr unsigned nFields=sizeof gcc/sizeof *gcc;
constexpr unsigned branches[] = {0x01f,0x0e0,0x160,0x260};
constexpr bool matchesPad(uint32_t v) {
    // Function 1, 2 mA, pull-up. If shared, both ownership bits must
    // indicate TLMM. Allow strong pull-up only with the same bias.
    return (v & ~0x3800u)==7u && (!(v&0x1800u) || (v&0x1800u)==0x1800u);
}
struct Observation {
    uint32_t cfg[nPins]{};
    unsigned votes=0, off=0;
    unsigned mux() const {
        unsigned result=0;
        for (unsigned i=0;i<4;++i)
            if (matchesPad(cfg[2*i]) && matchesPad(cfg[2*i+1])) result|=1u<<i;
        return result;
    }
    unsigned gates() const {
        unsigned result=0;
        for (unsigned i=0;i<4;++i)
            if ((votes & ~off & branches[i])==branches[i]) result|=1u<<i;
        return result;
    }
    // Votes and the absence of OFF do not prove frequency, ownership,
    // wrapper protocol, interconnect votes or power at the slave.
    int report(char *text, unsigned size) const {
        return snprintf(text,size,
            "BUSES st=stable cfg=%08x/%08x/%08x/%08x/%08x/%08x/%08x/%08x "
            "votes=%03x off=%03x mux=%x gates=%x applied=0",
            cfg[0],cfg[1],cfg[2],cfg[3],cfg[4],cfg[5],cfg[6],cfg[7],votes,off,mux(),gates());
    }
};

template<class Window, class Busy>
int snapshot(char *text, unsigned size, Busy busy) {
    if (!text || size<2) return -EINVAL;
    text[0]=0;
    Window windows[nPins+nPages];
    for (unsigned i=0;i<nPins+nPages;++i) {
        if (busy()) return -EBUSY;
        const uint64_t pa = i<nPins ? 0xf100000ull + pins[i]*0x1000ull
                                    : 0x100000ull + pages[i-nPins];
        if (!windows[i].open(pa)) return -EIO;
    }
    constexpr unsigned fields=nPins+nFields;
    unsigned data[fields]{};
    for (unsigned i=0;i<2*fields;++i) {
        if (i==fields) __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (busy()) return -EBUSY;
        const unsigned k=i<fields?i:2*fields-i-1;
        unsigned value;
        if (k<nPins) {
            value=windows[k].read(0);
            if (value==UINT32_MAX) return -EIO;
        } else {
            const auto &f=gcc[k-nPins];
            value=windows[nPins+f.page].read(f.offset);
            if (value==UINT32_MAX) return -EIO;
            value&=f.mask;
        }
        if (i<fields) data[k]=value;
        else if (data[k]!=value) return -EBUSY;
    }
    if (busy()) return -EBUSY;
    Observation o;
    for (unsigned i=0;i<nPins;++i) o.cfg[i]=data[i];
    const auto hub=data[nPins+1];
    o.votes=data[nPins] | ((hub&0x180)>>2) | ((hub&0xe000)>>6);
    for (unsigned i=0;i<10;++i) if (data[nPins+2+i]) o.off|=1u<<i;
    const int n=o.report(text,size);
    if (n<=0 || unsigned(n)>=size) { text[0]=0; return -EOVERFLOW; }
    return n;
}
} // namespace nx_pads
