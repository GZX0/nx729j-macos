// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the clock owner, admission, worker, wire and rollback as one unit.
#pragma once
struct Peripheral: Model {
    using Bus=accessory_model::Bus;
    Bus bus;
    unsigned q, resetCalls=0, resetReads=0, supply=0, packCount=0;
    unsigned dropReset=0, conflictAt=0, badRead=0, ioCount=0, clkWrites=0;
    uint32_t levels=3, driving=15, connectedPads=7;
    bool blockPower=false, changedPack=false, loseRail=false, hot=false, latePower=false;
    bool denyReset=false, sick=false, gated=false;
    unsigned settings[timingCount]{};
    explicit Peripheral(unsigned op):Model(prerequisite(op)),bus(op-firstRead),q(op) {}
    unsigned pad(unsigned g,unsigned off) {
        assert(g==port.first || g==port.first+1);
        const unsigned value=Model::pad(g,off);
        return value==7?connectedPads:value;
    }
    unsigned gcc(unsigned reg) {
        unsigned v=Model::gcc(reg);
        return !gated && (v&2u) && (reg==0x23140 || reg==0x233d0)?2:v;
    }
    bool connect(const Port &p,bool writing) {
        assert(writing && !p.uart() && &p==&ports[prerequisite(q)-1]);
        return Model::connect(p,false);
    }
    uint64_t pack(nx_battery::Reading &r) {
        active();
        r={2,74,1,1,8070000,331000,hot?421:344,501,550};
        if (++packCount>1 && changedPack) ++r.sampledMs;
        if (packCount>1 && latePower) time+=50000;
        return blockPower?20501:570;
    }
    bool rail(nx_trigger::Rail &out) {
        active(); assert(bus.id<2);
        out={nx_trigger::Rail::Ready,179,135,128,2960,2960};
        if (++supply>1 && loseRail) out.applied=out.requested=3008;
        if (sick) out.enable=0;
        return true;
    }
    bool openResets(unsigned mask) {
        assert(!resetCalls++ && mask==(bus.id<2?0u:bus.id==3?2u:13u));
        return !denyReset;
    }
    unsigned reset(unsigned i,unsigned reg) {
        active(); assert(resetCalls==1 && (resetMask(whichTarget(q))&(1u<<i)));
        if (++resetReads==dropReset) { driving=levels=0; return 0xffffffff; }
        if (!reg) return driving&(1u<<i)?0x203:1;
        assert(reg==4 && (driving&(1u<<i)));
        return levels&(1u<<i)?3:0;
    }
    bool read(unsigned reg,unsigned &v) {
        active();
        if (++ioCount==badRead) return false;
        if (ioCount==conflictAt) gccVotes^=port.bit;
        if (reg==0x68) { v=0x0312;return true; }
        if (reg==0xc40 || reg==0xc48 || reg==0xd40 || reg==0xd48 || reg==0x2004) {
            assert(bus.id==0);v=0;return true;
        }
        for (unsigned i=0;i<timingCount;++i) if (timing[i].reg==reg) {
            v=settings[i]; return true;
        }
        return bus.read(reg,v);
    }
    bool write(unsigned reg,unsigned v) {
        active();
        assert(permitted(whichTarget(q),reg,v));
        if (++ioCount==badRead) return false;
        for (unsigned i=0;i<timingCount;++i) if (timing[i].reg==reg) {
            assert(!bus.status && !bus.flags && !bus.needHold);
            assert(v==0 || v==timing[i].value);
            settings[i]=v; ++clkWrites; return true;
        }
        return bus.write(reg,v);
    }
    Report run() {
        const auto r=readDevice(*this,q);
        assert(r.retained==bool(nonce));
        if (!r.retained) assert(off && gccVotes==0x80000000u);
        if (!r.ok()) assert(!r.device.chip && !r.device.state);
        return r;
    }
};
static void devices() {
    using Bus=accessory_model::Bus;
    for (unsigned q=7;q<=11;++q) {
        auto t=whichTarget(q);
        const bool sar=q<9;
        for (unsigned cfg=0x100000;cfg<=0x100001;++cfg) {
            Peripheral parked(q); parked.root=cfg;
            const auto report=parked.run();
            assert(report.error==R::HardwareControl && !report.ok() && !report.writes);
            assert(!parked.packCount && !parked.resetCalls && !parked.ioCount && !parked.bus.requests);
        }
        Peripheral first(q);
        const auto ok=first.run();
        assert(ok.ok() && !ok.retained && ok.device.transfers==(sar?8u:4u));
        assert(ok.device.chip==(sar?0x20226205u:q==11?0x1a742b74u:0x9270u));
        assert(ok.device.state==(q==11?0u:2u) && ok.device.touched && ok.device.retired);
        assert(first.clkWrites==2*timingCount && first.supply==(sar?2u:0u));
        assert(first.packCount==2 && first.resetCalls==1 && first.bus.done==ok.device.transfers);
        for (auto v:first.settings) assert(!v);
        assert(!permitted(t,0x210,1) && !permitted(t,0x614,1) && !permitted(t,0xe1c,0));
        for (unsigned i=0;i<128;++i) {
            const unsigned addr=sar?(q==7?0x12:0x13):q==11?0x34:0x5a;
            const bool allow=i==addr || (q==11 && i==0x35);
            assert(permitted(t,0x600,0x08000004|(i<<9))==allow);
            assert(permitted(t,0x600,0x10000000|(i<<9))==allow);
            assert(!permitted(t,0x600,0x08000000|(i<<9)));
            assert(!permitted(t,0x600,0x10000004|(i<<9)));
        }
        unsigned allowed=0;
        for (unsigned i=0;i<=65535;++i) allowed+=permitted(t,0x700,i);
        assert(allowed==(sar?5u:q==11?1u:2u));
        for (unsigned j=0;j<64;++j) {
            Peripheral p(q);
            for (unsigned i=0;i<timingCount;++i)
                if (j&(1u<<i)) p.settings[i]=timing[i].value;
            assert(p.run().ok());
            for (unsigned i=0;i<timingCount;++i)
                assert(p.settings[i]==((j&(1u<<i))?timing[i].value:0));
        }
        for (unsigned i=0;i<timingCount;++i) {
            Peripheral p(q); p.settings[i]=i==4?0x302412:1;
            assert(!p.run().ok() && !p.clkWrites && !p.bus.requests);
        }
        for (unsigned i=0;i<13;++i) {
            Peripheral p(q);
            switch (i) {
                case 0:p.hot=true;break;
                case 1:p.blockPower=true;break;
                case 2:p.connectedPads=1;break;
                case 3:p.denyReset=true;break;
                case 4:p.gated=true;break;
                case 5:p.bus.fault=Bus::RtlLow;break;
                case 6:p.bus.fault=Bus::WrongMux;break;
                case 7:if (sar) p.sick=true; else p.driving=0;break;
                case 8:p.bus.fault=Bus::BadChip;break;
                case 9:p.changedPack=true;break;
                case 10:p.latePower=true;break;
                case 11:p.bus.fault=Bus::Nack;break;
                case 12:p.bus.fault=Bus::StuckTx;break;
            }
            auto r=p.run();
            assert(!r.ok());
            if (i<8) assert(!p.bus.requests && !p.clkWrites);
            if (i>=8 && i<=10) assert(!r.retained && r.device.retired);
            if (i>=11) assert(r.retained);
        }
        if (sar) {
            Peripheral p(q); p.loseRail=true;
            assert(!p.run().ok() && p.supply==2);
        } else {
            for (unsigned l=0;l<16;++l) {
                Peripheral p(q); p.levels=l;
                const bool pass=q==9?bool(l&1):q==10?bool(l&2):!(l&12);
                assert(p.run().ok()==pass);
                if (!pass) assert(!p.bus.requests && !p.clkWrites);
            }
        }
        for (unsigned i=1;i<=first.ioCount;++i) {
            Peripheral p(q);p.badRead=i;
            const auto r=p.run();
            if (r.ok() || p.ioCount!=i)
                fprintf(stderr,"unexpected I/O q=%u i=%u end=%u step=%u error=%u\n",q,i,p.ioCount,r.step,r.error);
            assert(!r.ok() && p.ioCount==i);
        }
        // Lose the actual clock vote on the first status read during
        // the survey. No register write to recover another owner's vote.
        Peripheral peer(q);peer.conflictAt=1;
        const auto blocked=peer.run();
        assert(!blocked.ok() && blocked.retained && !peer.bus.requests && !peer.clkWrites);
        for (unsigned i=1;i<=first.resetReads;++i) {
            Peripheral p(q);p.dropReset=i;
            const auto r=p.run();
            assert(!r.ok() && p.resetReads==i);
        }
        for (unsigned i=1;i<=first.step;++i) {
            Peripheral p(q);p.revocation=i;
            const auto r=p.run();
            assert(!r.ok() && !p.sentAfterRevoke);
        }
        printf("device %u: %u I/O, %u reset observations, %u revocations\n",
               q,first.ioCount,first.resetReads,first.step);
    }
}
