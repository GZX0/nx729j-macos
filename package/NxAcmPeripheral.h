// SPDX-License-Identifier: BSD-2-Clause-Patent
// One opt-in CDC ACM or CDC NCM on the already clocked, halted route.
// IO is the narrow NxUsbPort adapter. No access to a host aperture,
// power source, PHY tuning, role switch or an early-boot SMMU mapping.
#pragma once
#include "NxAcmLive.h"
#include "NxUsbSerial.h"

namespace nx_usb::pc {
template<class IO,class Pipe=Acm> class Peripheral final {
    Backend bus{};
    IO io{};
    Activity status{};
    Serial<Peripheral,true,Pipe> serial{};
    DualSession<Peripheral> dual{*this};
    friend class Serial<Peripheral,true,Pipe>;
    friend class DualSession<Peripheral>;
    bool attempted=false,blocked=false,closing=false;
    uint64_t started=0,client=0,last=0;

    bool fail(Failure reason) {
        if (status.error==None) status.error=reason;
        return false;
    }
    void note(Stage stage) {
        status.stage=stage;
        serial.activity(status);
        bus.update(bus.context,status);
    }
    bool local(const dma::Config &c) {
        if (blocked || !io.healthy() ||
            !bus.local(bus.context,bus.window,c) || !io.dualPeripheralReady()) {
            blocked=true;
            return fail(Owner);
        }
        return true;
    }
    bool local() {return local(bus.config);}
    bool live() {
        if (!local()) return false;
        if (!closing && (status.error!=None || !bus.monitor(bus.context))) return fail(Health);
        return local();
    }
    bool verify(bool running) {
        if (!live() || !bus.verify(bus.context,bus.window,bus.config,running)) {
            if (status.error==None) {blocked=true; fail(Domain);}
            return false;
        }
        return live();
    }
    bool handoff(bool initial) {
        Frame f{};
        auto read=[&](uint64_t address,uint32_t &word) {return readPhysical(address,word);};
        return (live() && f.capture(read) && (initial ? f.same(bus.witness) : f.silicon(bus.witness)) &&
                dual.eligible(bus.config.generation) && live()) || fail(Port);
    }
    bool held(const dma::Config &c) {
        // One complete owner, translation identity, clock and role check
        // per MMIO. If ownership ever lapses, latch it even on reads.
        return c.generation==bus.config.generation && local(c) && (closing || status.error==None);
    }
    bool peripheralHeld(uint64_t id) {return id==bus.config.generation && held(bus.config);}
    bool dualPeripheralReady(uint64_t id) {return peripheralHeld(id) && io.dualPeripheralReady();}
    Vbus physicalVbus(uint64_t id) {
        return peripheralHeld(id) ? io.physicalVbus() : Vbus::Unknown;
    }
    bool readPhysical(uint64_t pa,uint32_t &word) {
        return local() && io.readPhysical(pa,word);
    }
    bool writeDualScratch(uint64_t pa,uint32_t word) {
        if (!live()) return false;
        ++status.scratch;
        return io.writeDualScratch(pa,word) && local();
    }
    // Called before clearing even one byte of DMA. Verification includes
    // both original allocation identities, every PTE and all bank tags.
    bool verifyPeripheral(dma::Window w,const dma::Config &c) {
        note(Tables);
        if (!bus.local(bus.context,w,c) || !verify(false)) return false;
        note(Reset);
        return live();
    }
    bool afterReset(const dma::Config &c) {
        note(Layout);
        return held(c) && handoff(false) && verify(false);
    }
    bool beforeRun(const dma::Config &c) {
        using namespace sm8750usb::dwc3;
        note(Session);
        if (!held(c) || !verify(false) || rd(GEVNTADRLO)!=dma::kIova || rd(GEVNTADRHI) ||
            rd(GEVNTSIZ)!=(GEVNTSIZ_INTMASK|sm8750usb::Layout::kEventBytes) ||
            rd(GEVNTCOUNT) || rd(DALEPENA)!=3 || !live() || !dual.begin(c.generation))
            return fail(Port);
        note(Run);
        return verify(false) && physicalVbus(c.generation)==Vbus::Present && live();
    }
    uint32_t rd(uint32_t off) {
        return held(bus.config) ? io.rd(off) : UINT32_MAX;
    }
    void wr(uint32_t off,uint32_t v) {
        if (!held(bus.config)) return;
        if (closing && off!=0xc704 && off!=0xc40c) {blocked=true;fail(Owner);return;}
        if (off==0xc704 && (v>>31) && (!dual.active() || closing || !live())) return;
        ++status.writes;
        io.wr(off,v);
        if (!io.healthy()) {blocked=true;fail(Port);}
    }
    void barrier() {io.barrier();}
    void udelay(unsigned us) {io.udelay(us);}
    uint64_t nowUs() {return io.nowUs();}
public:
    Peripheral()=default;
    Peripheral(const Peripheral &)=delete;
    Peripheral &operator=(const Peripheral &)=delete;
    Phase phase() const {return serial.phase();}
    Pipe &pipe() {return serial.pipe();}
    const Activity &activity() const {return status;}
    static void registered(void *ctx) {
        auto &self=*static_cast<Peripheral *>(ctx);
        self.status.node=true;
        self.note(Ready);
    }
    bool start(const Backend &ops) {
        if (attempted) return false;
        attempted=true;
        if (!ops.valid() || ops.network!=Pipe::network) return fail(Owner);
        if constexpr (Pipe::network) if (!pipe().prepared()) return fail(Node);
        bus=ops;
        note(Mappings);
        if (!bus.monitor(bus.context) || !bus.local(bus.context,bus.window,bus.config) ||
            !io.prepare() || !io.bindComputer(bus.misc)) return fail(Port);
        if constexpr (Pipe::network) if (!io.networkOnly()) return fail(Port);
        note(Handoff);
        if (!handoff(true) || !serial.start(*this,bus.window,bus.config) ||
            !dual.active() || !local()) return fail(Gadget);
        started=client=last=nowUs();
        note(Ready);
        return true;
    }
    bool poll() {
        if (closing || phase()!=Phase::Online || !dual.active() || !live() ||
            physicalVbus(bus.config.generation)!=Vbus::Present) return fail(Health);
        const auto now=nowUs();
        if (now<last || now-last>=500000) return fail(Health);
        last=now;
        if (!serial.poll() || !local()) return fail(Gadget);
        ++status.polls;
        const auto previous=status;
        serial.activity(status);
        if constexpr (Pipe::network) {
            if (status.net.ended || status.net.reason) return fail(Node);
            if (status.badBlocks>=8) return fail(Gadget);
        }
        if (!status.configured && now-started>=30000000) return fail(WaitHost);
        if (status.open) client=now;
        if (now-client>=90000000) return fail(WaitClient);
        if (!(status.polls%128) || status.dtr!=previous.dtr || status.open!=previous.open ||
            status.connects!=previous.connects || status.configured!=previous.configured ||
            status.node!=previous.node || status.net.links!=previous.net.links)
            note(Ready);
        return true;
    }
    // A stale connection can revoke service, never authorize a new start.
    // Teardown relies on current local ownership, a fresh SMMU check and
    // the original matched pair. Lost ownership stops all writes.
    bool halt() {
        if (closing || (phase()!=Phase::Online && phase()!=Phase::Retained)) return false;
        closing=true;
        pipe().stop();
        status.node=false;
        note(Halt);
        if (!dual.active() || dual.retained() || !verify(true) || !serial.halt() || !local())
            return fail(Gadget);
        status.halted=true;
        if (rd(sm8750usb::dwc3::GEVNTCOUNT) || !verify(false) ||
            !dual.restore(bus.config.generation) || !local()) return fail(Port);
        note(Restored);
        return true;
    }
};
} // namespace nx_usb::pc
