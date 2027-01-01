// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "BootResetCore.h"
static int observed(volatile uint32_t *, const br_arbiter *, int, uint8_t, uint8_t *);
#define br_read8 observed
#include "NxUsbPort.h"
#undef br_read8
#if WITH_GADGET
#include "NxUsbAcm.h"
#include "Dwc3Gadget.h"
#include "NxAcmPeripheral.h"
#endif
using namespace nx_usb;
bool otherObserver();

// IOKit facade. Only the nine known (16 KiB aligned) ranges can map.
static constexpr uint64_t addr[] = {0x138000, 0x150000, 0x110000, 0x1fd4000, 0xa60c000,
                                    0xa6f8000, 0xc400000, 0xc42c000, 0xc440000};
static uint32_t memory[9][0x8000 / 4];
static unsigned allocated, mapped, dropped, released, fault, failAt;
static IODeviceMemory objects[9];
static IOMemoryMap maps[9];
static uint64_t ns;
static unsigned samples, error;
static uint8_t sink, sm, misc;
static uint32_t &core(unsigned off) {
    assert(off >= 0xc000 && off < 0xd000 && !(off & 3));
    return memory[4][(off - 0xc000) / 4];
}
static uint32_t &glue(unsigned off) { return memory[5][off / 4]; }
static unsigned size(unsigned i) { return i == 8 ? 0x8000 : 0x4000; }
IODeviceMemory *IODeviceMemory::withRange(uint64_t pa, unsigned length) {
    unsigned i = allocated++;
    assert(i < 9 && addr[i] == pa && length == size(i) && !(pa & 0x3fff));
    objects[i].i = i;
    return fault == 1 && failAt == i ? nullptr : &objects[i];
}
IOMemoryMap *IODeviceMemory::map(IOOptionBits mode) {
    assert(mode == ((i == 4 || i == 5 || i == 8) ? 3u : 7u));
    ++mapped;
    maps[i].i = i;
    return fault == 2 && failAt == i ? nullptr : &maps[i];
}
void IODeviceMemory::release() { ++dropped; }
uint64_t IOMemoryMap::getLength() { return size(i) - (fault == 3 && failAt == i); }
uintptr_t IOMemoryMap::getVirtualAddress() {
    return fault == 4 && failAt == i ? 0 : uintptr_t(memory[i]);
}
void IOMemoryMap::release() { ++released; }
void IODelay(unsigned us) { ns += uint64_t(us) * 1000; }
uint64_t mach_absolute_time() { return ns; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *out) { *out = t; }
static int observed(volatile uint32_t *obs, const br_arbiter *arb, int id, uint8_t off, uint8_t *byte) {
    assert(!otherObserver() && obs == memory[8] && !arb->ee);
    assert(arb->core == memory[6] && arb->cnfg == memory[7] + 0x1000 / 4);
    ++samples;
    if (error) return int(error);
    if (!id && off == 4) *byte = 0x51;
    else if (!id && off == 5) *byte = 0x47;
    else if (id == 767 && off == 4) *byte = 2;
    else if (id == 767 && off == 5) *byte = 0xae;
    else if (id == 767 && off == 6) *byte = sink;
    else if (id == 767 && off == 0x0a) *byte = sm;
    else if (id == 767 && off == 0x0b) *byte = misc;
    else assert(false);
    return 0;
}
static void reset() {
    memset(memory, 0, sizeof memory);
    allocated = mapped = dropped = released = fault = failAt = samples = error = 0;
    memory[0][0x1008 / 4] = memory[1][0x1c / 4] = 0x10000;
    memory[0][0x1060 / 4] = memory[0][0x1064 / 4] = memory[0][0x1068 / 4] = 1;
    memory[3][0x1108 / 4] = memory[3][0x1118 / 4] = 1;
    memory[6][0] = 0x70000001;
    memory[6][1] = 768;
    memory[6][0x2000 / 4] = 0x70100;
    memory[6][0x2000 / 4 + 767] = 0x72b00;
    core(0xc110) = 0x102001;
    core(0xc118) = 0x7e800000;
    core(0xc120) = 0x33313130;
    core(0xc140) = 0x4020400a;
    core(0xc144) = 0x1092486;
    core(0xc14c) = 0x10420086;
    core(0xc158) = 0x1834003f;
    core(0xc15c) = 0x8a00d86;
    core(0xc300) = 0x43;
    core(0xc304) = 0x43030d;
    core(0xc308) = 0x3500083;
    core(0xc380) = 0x313;
    core(0xc700) = 4;
    core(0xc704) = 0xf00000;
    core(0xc70c) = 0xd24a74;
    glue(0x808) = 4;
    glue(0x810) = 0x10000000;
    sink = 4; sm = 0x20; misc = 0x2b;
}
static void mapping() {
    for (unsigned i = 1; i <= 4; ++i) {
        for (unsigned j = 0; j < 9; ++j) {
            Port p;
            reset(); fault = i; failAt = j;
            assert(!p.prepare() && !p.healthy() && !p.prepare());
            assert(allocated == j + 1 && dropped == mapped && released == mapped - (i == 2));
        }
    }
    for (int i = 0; i < 7; ++i) {
        Port p;
        reset();
        switch (i) {
        case 0: memory[0][0x1008 / 4] = 0; break;
        case 1: memory[2][0x2000 / 4] = 1; break;
        case 2: memory[3][0x1108 / 4] = UINT32_MAX; break;
        case 3: core(0xc110) = 0x1000; break;
        case 4: core(0xc118) |= 1; break;
        case 5: core(0xc120) ^= 1; break;
        case 6: core(0xc14c) ^= 1; break;
        }
        assert(!p.prepare() && mapped == 9 && released == 9);
    }
}
static void protection() {
    reset();
    Port p;
    assert(p.physicalVbus() == Vbus::Unknown && !p.healthy());
    assert(p.prepare() && !p.prepare() && p.healthy() && !released && dropped == 9);
    const auto read = [&](uint64_t addr, uint32_t &v) { return p.readPhysical(addr, v); };
    const Report r = sample(read);
    const Wire w = inspect(r, read);
    assert(auditFifos(r, w) == FifoStatus::Ok && w.general == 4 && w.hs == 0x10000000 && !w.ss);
    constexpr uint64_t bad[] = {0, 0x139001, 0x150004, 0x1fd5114, 0xa600000, 0xa60c800,
                                 0xc440000, 0xc500000, 0xa6f880c, UINT64_MAX};
    uint32_t v;
    for (auto a : bad) assert(!p.readPhysical(a, v) && !p.writeDualScratch(a, 0));
    assert(p.dualPeripheralReady() && !p.hsPeripheralReady() && !p.writeScratch(0xa6f8810, 0x10100000));
    assert(!p.writeDualScratch(0xa6f8830, 0x1000000) && !p.writeDualScratch(0xa6f8810, 0x10100000));
    core(0xc700) = 0;
    assert(!p.writeDualScratch(0xa6f8810, 0x10100001));
    misc = 0;
    assert(!p.writeDualScratch(0xa6f8810, 0x10100000));
    assert(glue(0x810) == 0x10000000 && !glue(0x830));
    constexpr uint32_t badWrites[][2] = {{0,0}, {0xc110,0x1000}, {0xc200,0x140}, {0xc2c0,0x20000},
        {0xc300,1}, {0xc400,0x80000000}, {0xc404,1}, {0xc408,0x1000}, {0xc40c,5}, {0xc700,4},
        {0xc704,0x80f00000}, {0xc704,0xc0f00000}, {0xc708,0xffff}, {0xc720,0x3f},
        {0xc80c,0x407}, {0xc81c,0x409}, {0xc85d,0}, {0xc860,0}, {0xf8810,0x10100000}};
    for (const auto &item : badWrites) {
        reset();
        Port q;
        assert(q.prepare());
        uint32_t before[0x4000 / 4];
        memcpy(before, memory[4], sizeof before);
        q.wr(item[0], item[1]);
        assert(!q.healthy() && !memcmp(before, memory[4], sizeof before));
        assert(q.rd(0xc704) == UINT32_MAX);
    }
    for (unsigned i = 0; i < 6; ++i) {
        reset();
        Port q;
        assert(q.prepare());
        const unsigned ep = 0xc800 + i * 16;
        q.wr(ep, 0);
        q.wr(ep + 4, dma::kIova + 0x1000 + 32 * ((i + 1) % 6));
        q.wr(ep + 8, 0);
        assert(q.healthy());
        q.wr(ep + 12, 0x406);
        assert(!q.healthy() && !core(ep + 12));
    }
}
static void observer() {
    reset();
    Port p;
    assert(p.prepare());
    {
        ObserverGuard busy;
        assert(busy.ready() && p.physicalVbus() == Vbus::Unknown && !samples);
    }
    Sense initial{};
    assert(otherObserver() && p.physicalVbus(&initial) == Vbus::Present && samples == 16);
    assert(initial.state == 2 && initial.kind == 0x2ae && initial.misc == misc);
    sink = 0; sm = 0xc0; misc = 0;
    assert(p.physicalVbus() == Vbus::Absent && samples == 32);
    misc = 0x2b;
    assert(p.physicalVbus() == Vbus::Unknown && samples == 48);
    memory[7][0x1000 / 4 + 767] ^= 1;
    assert(p.physicalVbus() == Vbus::Unknown && samples == 48);
    memory[7][0x1000 / 4 + 767] ^= 1;
    memory[6][0x2000 / 4] ^= 1u << 24;
    assert(p.physicalVbus() == Vbus::Unknown && samples == 48);
    memory[6][0x2000 / 4] ^= 1u << 24;
    error = 1;
    assert(p.physicalVbus(&initial) == Vbus::Unknown && samples == 49 && !otherObserver());
    assert(initial.state == -3 && !initial.misc);
    assert(p.physicalVbus() == Vbus::Unknown && samples == 49);
}
struct Lease {
    Port port;
    bool peripheralHeld(uint64_t id) { return id == 1 && port.healthy(); }
    bool dualPeripheralReady(uint64_t) { return port.dualPeripheralReady(); }
    Vbus physicalVbus(uint64_t) { return port.physicalVbus(); }
    bool readPhysical(uint64_t pa, uint32_t &v) { return port.readPhysical(pa, v); }
    bool writeDualScratch(uint64_t pa, uint32_t v) { return port.writeDualScratch(pa, v); }
};
static void lifecycle() {
    Lease b;
    reset();
    DualSession<Lease> s(b);
    assert(b.port.prepare() && s.eligible(1));
    core(0xc700) = 0x200000;
    assert(s.begin(1) && glue(0x810) == 0x10100000 && glue(0x830) == 0x1000000);
    sink = 0; sm = 0xc0; misc = 0;
    assert(s.restore(1) && glue(0x810) == 0x10000000 && !glue(0x830));
    assert(!b.port.writeDualScratch(0xa6f8810, 0x10100000));
}
#if WITH_GADGET
static void commit(Port &port,uint32_t off,uint32_t v) {
    port.wr(off,v);
    assert(port.healthy() && core(off)==v);
    if (off==0xc704) {
        core(off)&=~(1u<<30);
        core(0xc70c)=(v>>31)?0:0xd24a74;
    }
    if (off==0xc40c) core(off)=0;
    if (off>=0xc800 && (off&15)==12) core(off)&=~0x400u;
}
// The same device-mode port guard, registers, paired scratch writes and
// real gadget. Only the physical completion of volatile stores is faked.
struct OnlineIo {
    Port port;
    bool prepare() {return port.prepare();}
    bool healthy() {return port.healthy();}
    bool bindComputer(unsigned m) {return port.bindComputer(m);}
    bool networkOnly() {return port.networkOnly();}
    bool dualPeripheralReady() {return port.dualPeripheralReady();}
    bool readPhysical(uint64_t a,uint32_t &v) {return port.readPhysical(a,v);}
    bool writeDualScratch(uint64_t a,uint32_t v) {return port.writeDualScratch(a,v);}
    Vbus physicalVbus() {return port.physicalVbus();}
    uint32_t rd(uint32_t off) {return port.rd(off);}
    void wr(uint32_t off,uint32_t v) {commit(port,off,v);}
    void barrier() {port.barrier();}
    void udelay(unsigned us) {port.udelay(us);}
    uint64_t nowUs() {return port.nowUs();}
};
#include "nx729j_ncm_wire.h"
#include "nx729j_ncm_worker.h"
static void online() {
    using namespace sm8750usb::dwc3;
    using Dev=pc::Peripheral<OnlineIo>;
    static uint8_t allocation[dma::kBytes+2*dma::kTableBytes];
    static uint8_t *bytes;
    static uint64_t *root;
    bytes=reinterpret_cast<uint8_t *>((uintptr_t(allocation)+16383)&~uintptr_t(16383));
    root=reinterpret_cast<uint64_t *>(bytes+dma::kBytes);
    struct State {
        unsigned verifies=0,failAt=0;
        unsigned transient=0;
        bool owned=true,healthy=true;
        pc::Activity log{};
    };
    for (unsigned f=0;f<34;++f) {
        reset(); sink=8; sm=0x19; misc=f&1?0xab:0xa9;
        State s{};
        memset(bytes,0xa5,dma::kBytes);
        pc::Frame frame{};
        {
            Port proof;
            assert(proof.prepare());
            assert(frame.capture([&](uint64_t a,uint32_t &v){return proof.readPhysical(a,v);}));
            assert(proof.bindComputer(misc) && !proof.bindComputer(misc));
            allocated=mapped=released=dropped=0;
        }
        pc::Backend b{&s,misc,frame,{bytes,dma::kBytes,root,dma::kTableBytes},
            {6,0x80000000,0x1000090000000,dma::kSid,dma::kIova,dma::kBytes,0x80a03020,0x38001,
             0xff44,0xc01027,0x1f303,1},
            [](void *p,dma::Window w,const dma::Config &c){
                auto &r=*static_cast<State *>(p);
                if (r.transient && !--r.transient) return false;
                return r.owned && c.generation==6 && w.data==bytes && w.tables==root;},
            [](void *p,dma::Window w,const dma::Config &c,bool running){
                State &r=*static_cast<State *>(p);
                assert(w.data==bytes && w.tables==root && c.generation==6 && r.owned);
                assert(running==(r.verifies==4));
                return ++r.verifies!=r.failAt;},
            [](void *p){return static_cast<State *>(p)->healthy;},
            [](void *p,const pc::Activity &t){static_cast<State *>(p)->log=t;}};
        Dev d{};
        if (f<18) {
            switch(f) {
                case 0: b.config.cbar=0x1f300; break;
                case 1: b.config.tcr=0x803020; break;
                case 2: b.config.sid^=1; break;
                case 3: b.window.bytes-=4096; break;
                case 4: b.window.data++; break;
                case 5: b.verify=nullptr; break;
                case 6: b.witness.valid=false; break;
                case 7: b.misc^=2; break;
                case 8: core(0xc308)^=1; break;
                case 9: core(GEVNTCOUNT)=4; break;
                case 10: glue(0x810)|=0x100000; break;
                case 11: sink=4; break;
                case 12: sm=0x39; break;
                case 13: b.witness.idle.cfg^=1; break;
                default: s.failAt=f-13;
            }
            assert(!d.start(b) && !d.start(b) && !(core(DCTL)>>31));
            if (f<15) assert(!d.activity().writes && bytes[0]==0xa5);
            if (f>=14) assert(s.verifies==f-13 && d.activity().error==pc::Domain);
            if (f==17) assert(!d.halt() && d.activity().scratch==2);
            continue;
        }
        assert(d.start(b) && !d.start(b) && d.phase()==Phase::Online && s.verifies==4);
        assert(s.log.stage==pc::Ready && !s.log.node && s.log.scratch==2 && core(DCTL)>>31);
        Dev::registered(&d);
        assert(s.log.node && d.poll());
        if (f==18) {
            for (unsigned j=0;j<110 && d.poll();++j) ns+=300000000;
            assert(d.activity().error==pc::WaitHost && d.halt()); continue;
        }
        if (f==19) {ns+=500000000;assert(!d.poll() && d.halt());continue;}
        unsigned pos=0;
        auto event=[&](uint32_t e) {
            memcpy(bytes+pos,&e,4); pos+=4;
            core(GEVNTCOUNT)=4;
            assert(d.poll() && !core(GEVNTCOUNT));
        };
        auto trb=[&](unsigned ep) {
            auto *t=reinterpret_cast<uint32_t *>(bytes+sm8750usb::Layout::kTrbs+32*ep);
            assert(t[3]&TRB_HWO);
            return t;
        };
        auto done=[&](unsigned ep,unsigned residual=0) {
            auto *t=trb(ep); t[3]&=~TRB_HWO; t[2]=residual;
            event((ep<<1)|(EPT_XFER_COMPLETE<<6));
        };
        auto setup=[&](uint8_t type,uint8_t op,uint8_t value) {
            const uint8_t data[]={type,op,value,0,0,0,0,0};
            memcpy(bytes+sm8750usb::Layout::kSetup,data,8);
            done(0); event(2|EPT_XFER_NOT_READY<<6|EP0_NOTREADY_STATUS<<12); done(1);
        };
        event(1|DEVT_RESET<<8); event(1|DEVT_CONNECT_DONE<<8);
        setup(0,5,42); setup(0,9,1);
        assert(s.log.configured && !s.log.open && s.log.resets==1 && s.log.speed==0);
        if (f==20) {
            for (unsigned j=0;j<310 && d.poll();++j) ns+=300000000;
            assert(d.activity().error==pc::WaitClient && d.halt()); continue;
        }
        setup(0x21,0x22,1);
        const auto id=d.pipe().acquire();
        assert(id && !d.pipe().acquire() && d.poll() && s.log.open && s.log.dtr);
        const uint8_t outgoing[]={0,1,0xfe,0xff,7};
        const uint8_t incoming[]={4,5,0,7,0x81};
        uint8_t out[5]{};
        assert(d.pipe().write(id,outgoing,5)==5 && d.poll());
        assert(!memcmp(bytes+(trb(5)[0]-dma::kIova),outgoing,5));
        done(5);
        auto *t=trb(4);
        memcpy(bytes+(t[0]-dma::kIova),incoming,5);
        done(4,(t[2]&0xffffff)-5);
        assert(d.pipe().read(id,out,5)==5 && !memcmp(out,incoming,5));
        const auto stores=d.activity().writes;
        switch(f) {
            case 21: setup(0x21,0x22,0); assert(!d.pipe().live(id)); break;
            case 22: s.healthy=false; break;
            case 23: sink=0;sm=0xc0;misc=0;break;
            case 24: misc^=2; break;
            case 25: s.owned=false; break;
            case 26: core(GCTL)=0x1000; break;
            case 27: glue(0x830)=0; break;
            case 28: memory[0][0x1068/4]=0; break;
            case 29: s.failAt=5; break;
            case 30: s.failAt=6; break;
            case 31: core(GEVNTCOUNT)=4097; break;
            case 32: sm=0x39; break;
            case 33: s.transient=4; break; // one failed lease check inside device()
        }
        if (f!=21 && f!=29 && f!=30) assert(!d.poll());
        if (f<24) {
            assert(d.halt() && !d.halt() && !d.poll() && d.activity().halted && s.verifies==6);
            assert(!s.log.node && s.log.scratch==4 && s.log.stage==pc::Restored && !(core(DCTL)>>31));
            assert(glue(0x810)==0x10000000 && !glue(0x830));
        } else {
            assert(!d.halt() && !d.halt() && d.activity().scratch==2);
            if (f>=25 && f<=29) assert(stores==d.activity().writes);
            if (f==33) assert(!s.transient && stores==d.activity().writes && d.activity().error==pc::Owner);
        }
        assert(!d.pipe().live(id));
    }
}
struct Hal : Lease, Acm {
    alignas(64) uint8_t bytes[0x20000]{};
    uint8_t *dma() { return bytes; }
    uint64_t dmaPhys() { return nx_usb::dma::kIova; }
    void note(const char *, ...) {}
    void barrier() { port.barrier(); }
    uint64_t nowUs() { return port.nowUs(); }
    void udelay(unsigned us) { port.udelay(us); }
    uint32_t rd(uint32_t off) { return port.rd(off); }
    void wr(uint32_t off, uint32_t v) {
        commit(port,off,v);
    }
};
static void gadget() {
    reset();
    static Hal h{};
    DualSession<Hal> s(h);
    assert(h.port.prepare() && s.eligible(1));
    sm8750usb::Gadget<Hal> g{};
    g.bind(&h, 1, sm8750usb::kProduct, 0, false);
    uint32_t waited = 0;
    assert(g.softReset(true, &waited) && s.eligible(1) && g.init() && s.begin(1));
    assert(g.run(10) && h.port.healthy() && h.nowUs() >= 51000);
    using namespace sm8750usb::dwc3;
    unsigned pos = 0;
    auto event = [&](uint32_t e) {
        memcpy(h.bytes + pos, &e, sizeof e);
        pos += 4;
        core(GEVNTCOUNT) = 4;
        assert(g.poll() == 1 && !g.wedged() && h.port.healthy());
    };
    auto done = [&](unsigned ep) {
        auto *trb = reinterpret_cast<uint32_t *>(h.bytes + sm8750usb::Layout::kTrbs + 32 * ep);
        assert(trb[3] & TRB_HWO);
        trb[3] &= ~TRB_HWO;
        trb[2] = 0;
        event((ep << 1) | (EPT_XFER_COMPLETE << 6));
    };
    auto setup = [&](uint8_t type, uint8_t op, uint8_t value) {
        const uint8_t data[] = {type, op, value, 0, 0, 0, 0, 0};
        memcpy(h.bytes + sm8750usb::Layout::kSetup, data, 8);
        done(0);
        event(2 | EPT_XFER_NOT_READY << 6 | EP0_NOTREADY_STATUS << 12);
        done(1);
    };
    event(1 | DEVT_RESET << 8);
    event(1 | DEVT_CONNECT_DONE << 8);
    setup(0, 5, 42);
    setup(0, 9, 1);
    setup(0x21, 0x22, 1);
    assert(h.acquire() && core(DALEPENA) == 0x3b && ((core(DCFG) >> 3) & 127) == 42);
    g.pump();
    setup(0x21, 0x22, 0);
    assert(g.halt(10) && s.restore(1) && !glue(0x830) && glue(0x810) == 0x10000000);
}
#endif
int main() {
    mapping();
    protection();
    lifecycle();
#if WITH_GADGET
    gadget();
    online();
    networkCases();
    networkWorkers();
#endif
    observer(); // leaves channels permanently retired after timeout
    return 0;
}
