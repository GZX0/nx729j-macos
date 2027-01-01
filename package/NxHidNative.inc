// SPDX-License-Identifier: BSD-2-Clause-Patent
// Member functions of xhci::hid::Transport. Only the independent 480
// Mbit/s host on a powered hub may opt into the native control grammar.
// The existing limited probes do not ring the hub interrupt doorbell.
    bool handoff(const HubConfig &cfg,bool allowOutlets=false) {
        if (hostNative || outlets!=allowOutlets || directSpeed || releasing || !epoch || total || perPort!=500 ||
            !cfg.number || !cfg.selfPowered || (cfg.protocol!=1 && cfg.protocol!=2) ||
            cfg.endpoint<0x81 || cfg.endpoint>0x8f || !cfg.interval || cfg.interval>16 ||
            cfg.packet<(ports+8)/8 || cfg.packet>1024 || cfg.packet!=cfg.payload ||
            !healthy() || !ctx.hubConfigured(root,ports,tt)) return false;
        const unsigned ep=Area::dci(cfg), base=outCtx+ep*caps.stride;
        if ((mem.get(outCtx)>>27)!=ep || mem.get(base+16)!=((cfg.packet<<16)|cfg.packet) ||
            (mem.get(base+4)>>16)!=cfg.packet || ((mem.get(base)>>16)&255)!=cfg.interval-1 ||
            mem.get(base+8)!=(iova(parked)|1u) || mem.get(base+12)) return false;
        statusPipe.ep={0,0,cfg.endpoint,cfg.packet,cfg.interval,0};
        statusPipe.ring={parked,parkedSize,0,1};
        hostNative=true;
        return healthy();
    }
    unsigned assigned(unsigned slot) {
        if (!hostNative || directSpeed || releasing || !slot ||
            (slot!=1 && !find(slot)) || !healthy()) return 0;
        bus.fence();
        const unsigned pos=(slot==1?outCtx:slotBase(slot))+12;
        const auto v=mem.get(pos);
        const unsigned state=v>>27, addr=v&255;
        if (!addr || addr>127 || (state!=3 && (slot==1 || state!=2))) return 0;
        for (unsigned j=1;j<=5;++j)
            if (j!=slot && (j==1 || find(j)) &&
                (mem.get((j==1?outCtx:slotBase(j))+12)&255)==addr) return 0;
        bus.fence();
        return healthy() && mem.get(pos)==v?addr:0;
    }
    bool hubDescriptor(unsigned kind,uint8_t *data,unsigned bytes) {
        // There is no arbitrary setup-packet entry. Symbols, serials
        // and string indices never pass through this EP0 path.
        if (!hostNative || releasing || !data || !healthy()) return false;
        if (kind==0x100 && bytes==18)
            return ep0Transfer(1,0x80,6,kind,0,data,bytes);
        if (kind==0x200 && (bytes==9 || bytes==25 || bytes==41))
            return ep0Transfer(1,0x80,6,kind,0,data,bytes);
        if (kind==0x2900 && bytes==7+2*((ports+8)/8))
            return ep0Transfer(1,0xa0,6,kind,0,data,bytes);
        return false;
    }
    // The caller must have selected the validated configuration. Only
    // the two already allocated IN pipes can supply a report descriptor.
    bool reportDescriptor(unsigned slot,const Endpoint &ep,uint8_t *data,unsigned bytes) {
        auto *d=find(slot);
        if (!hostNative || releasing || !d || d->fault || !data || !bytes || bytes>Device::maxBytes ||
            bytes!=ep.reportBytes || !healthy()) return false;
        for (unsigned i=0;i<d->n;++i) {
            auto &pipe=d->pipes[i];
            if (!same(ep,pipe.ep) || pipe.descriptor || pipe.waiting || pipe.completed) continue;
            if (!ep0Transfer(slot,0x81,6,0x2200,ep.interface,data,bytes)) return false;
            pipe.descriptor=true;
            // HID 1.11 section 7.2.6: the reset default is report mode.
            // Permit disconnect accounting, without sending SET_PROTOCOL.
            pipe.protocol=true;
            return true;
        }
        return false;
    }
    bool nativeProtocol(unsigned slot,const Endpoint &ep,unsigned value) {
        auto *d=find(slot);
        if (!hostNative || releasing || !d || d->fault || value>1 || !healthy()) return false;
        for (unsigned i=0;i<d->n;++i) {
            auto &pipe=d->pipes[i];
            if (!same(ep,pipe.ep) || !pipe.descriptor || !pipe.protocol ||
                pipe.waiting || pipe.completed) continue;
            return ep0Transfer(slot,0x21,11,value,ep.interface,nullptr,0);
        }
        return false;
    }
    // HID 1.11 keyboard lock indicators. No general OUT transfer or
    // caller-supplied DMA target. The caller has proved either boot
    // protocol or the complete, unnumbered five-LED report layout.
    bool nativeIndicators(unsigned slot,const Endpoint &ep,unsigned out,uint8_t mask) {
        auto *d=find(slot);
        if (!hostNative || !d || d->fault || releasing || ep.protocol!=Keyboard ||
            mask>31 || slot==forkSlot || slot==1 || !healthy()) return false;
        unsigned j=0;
        while (j<d->n && !same(ep,d->pipes[j].ep)) ++j;
        if (j==d->n || !d->pipes[j].protocol || !d->pipes[j].descriptor) return false;
        if (out) {
            const auto &dir=d->indicator;
            if (out!=dir.address || dir.interface!=ep.interface || !dir.packet || out>15) return false;
            const auto a=Contexts::indicatorByte(slot);
            mem.p[a]=mask;
            const auto off=push(d->indicatorRing,iova(a),0,1,(1u<<10)|32,true);
            if (!door(off,slot,out*2)) return false;
            for (unsigned turn=0;turn<4000;++turn) {
                Event e{};
                const int rc=pop(e);
                if (rc<0) return false;
                if (!rc) {bus.delayUs(100);continue;}
                if (e.kind==32 && e.slot==slot && e.id==2*out) {
                    if (e.ptr!=iova(off) || e.code!=1 || e.residual) return fail();
                    bus.fence();mem.p[a]=0;
                    return !d->fault && healthy();
                }
                if (!other(e)) return false;
            }
            return fail();
        }
        // SET_REPORT(Output, ID 0) via the control pipe. TRT=OUT,
        // data stage OUT and status IN. Do not generalize EP0 writes.
        const auto a=Contexts::data(slot);
        mem.p[a]=mask;
        auto &ring=d->ep0;
        const auto first=push(ring,0x02000921u,ep.interface|(1u<<16),8,(2u<<10)|64|(2u<<16),true);
        push(ring,iova(a),0,1,3u<<10,false);
        const auto last=push(ring,0,0,0,(4u<<10)|32|(1u<<16),false);
        if (!door(first,slot,1) || !wait(last,slot,nullptr,true)) return false;
        bus.fence();mem.p[a]=0;
        return !d->fault && healthy();
    }
    bool nativeIdle(unsigned slot,const Endpoint &ep,bool set,unsigned duration,uint8_t *value) {
        auto *d=find(slot);
        if (!hostNative || !d || d->fault || releasing || ep.protocol!=Keyboard ||
            duration>255 || (!set && (!value || duration)) || !healthy()) return false;
        for (unsigned i=0;i<d->n;++i) {
            const auto &p=d->pipes[i];
            if (!same(ep,p.ep) || !p.protocol || !p.descriptor) continue;
            return set?ep0Transfer(slot,0x21,10,duration<<8,ep.interface,nullptr,0):
                       ep0Transfer(slot,0xa1,2,0,ep.interface,value,1);
        }
        return false;
    }
    int bitmap(uint8_t *data,unsigned capacity,unsigned slot=1) {
        if (!hostNative || !data || !capacity || releasing || stoppingHub || disablingBranch ||
            !healthy()) return -1;
        const bool second=slot!=1;
        auto *d=second?find(slot):nullptr;
        if (second && (!d || !forkPorts || slot!=forkSlot || !branchPipe.ep.address)) return -1;
        auto &p=second?branchPipe:statusPipe;
        const unsigned addr=second?Contexts::input(slot,0):statusBuffer;
        const unsigned count=second?forkPorts:ports;
        for (unsigned n=0;n<16;++n) {
            Event event{};
            const int rc=pop(event);
            if (rc<0 || (rc && !other(event))) return -1;
            if (!rc) break;
        }
        if (second && d->fault) return lostTransfer;
        if (!(second?ctx.branchConfigured():ctx.hubConfigured(root,ports,tt))) {fail(); return -1;}
        if (p.waiting) return 0;
        if (p.completed) {
            if (!p.bytes || p.bytes>2 || p.bytes>capacity) { fail(); return -1; }
            bus.fence();
            unsigned mask=0;
            for (unsigned i=0;i<p.bytes;++i) mask|=unsigned(mem.p[addr+i])<<(8*i);
            if (!mask || (mask>>(1+count)) || !healthy()) { fail(); return -1; }
            for (unsigned i=0;i<p.bytes;++i) data[i]=uint8_t(mask>>(8*i));
            p.completed=false;
            return int(p.bytes);
        }
        clear(addr,p.ep.packet);
        if (!(second?ctx.branchQueued(slot,p.ring.at(),p.ring.cycle):
              ctx.statusQueued(p.ring.at(),p.ring.cycle))) {fail(); return -1;}
        p.ptr=push(p.ring,iova(addr),0,p.ep.packet,(1u<<10)|36,true);
        p.waiting=true;
        return door(p.ptr,slot,dci(p.ep))?0:-1;
    }
private:
    bool retireBitmap() {
        if (!hostNative || releasing || stoppingHub || total || !healthy()) return false;
        auto &p=statusPipe;
        if (p.waiting) {
            stoppingHub=true;
            const auto at=push(cmd,0,0,0,(15u<<10)|(dci(p.ep)<<16)|(1u<<24),true);
            if (!door(at,0,0) || !wait(at,1)) return false;
            bus.fence();
            const unsigned base=outCtx+caps.stride*dci(p.ep);
            if ((mem.get(base)&7)!=3 || !healthy()) return false; // Stopped
            p.waiting=false;
        }
        clear(statusBuffer,p.ep.packet);
        bus.fence();
        return healthy();
    }
public:
