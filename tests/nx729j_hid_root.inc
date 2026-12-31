// SPDX-License-Identifier: BSD-2-Clause-Patent
// A standalone root LS/FS receiver. Reuse the physical USB2 board model
// from nx729j_hid_probe.cpp, but implement all slot-1 doorbells separately.
// No artificial hub descriptor or downstream port changes are provided.
enum class RootFault {
    None, Dirty, TT, WrongMps, BadId, WrongDevice, OverBudget, BadSize, Bulk,
    InitialConfig, PacketIgnored, WrongControl, Late, MissingConfig, Changed,
    Removed, OverCurrent, BadEvent, BadRelease, NoHalt, Empty
};
struct RootInput : Handset {
    using Ring=downstream::Model::Ring;
    Ring ctl{},in[2]{};
    downstream::Child device{};
    unsigned nextCommand=2,reportsQueued=0,configs=0,evaluated=0,protocols=0;
    RootFault problem;
    RootInput(unsigned width,unsigned rate,unsigned flip,unsigned combo,RootFault fault=RootFault::None,
              bool source=true)
        : Handset(source,flip),problem(fault) {
        stride=width;
        reg(16)=(ext<<14)|(width==64?4:0);
        speed=rate;
        if (combo==4) device.initReceiver();
        else device.init(combo,rate);
        ctl.init(control,256);
        if (problem==RootFault::WrongMps) device.mps=rate==hid::Low?16:12;
        if (problem==RootFault::OverBudget) device.cfg[8]=51;
        if (problem==RootFault::Bulk) device.cfg[30]=2;
        if (problem==RootFault::BadSize) device.cfg[3]=3;
    }
    void copy(unsigned dst,unsigned src) {
        for (unsigned j=0;j<stride;j+=4) mem.put(dst+j,mem.get(src+j));
    }
    void eventFor(unsigned off,unsigned dci) {
        push(iova(off),0,1u<<24,(1u<<24)|(dci<<16)|((dci?32u:33u)<<10)|1);
    }
    void executeRoot() {
        const auto off=commands+16*nextCommand++;
        const auto word=mem.get(off+12);
        assert((word&1) && (word>>24)==1 && !mem.get(off+4) && !mem.get(off+8));
        const unsigned kind=word>>10&63;
        if (kind==10) {
            assert(!mem.get(off) && !devConfig && releases==1 && !disabled);
            disabled=true;
            eventFor(off,0);
            return;
        }
        assert(mem.get(off)==iova(inCtx) && !mem.get(inCtx));
        const unsigned flags=mem.get(inCtx+4),ctx=inCtx+stride,ep=ctx+stride;
        if (kind==11) {
            assert(!active && flags==3 && !mem.get(ctx+8));
            assert(mem.get(ctx)==((1u<<27)|(speed<<20)) && mem.get(ctx+4)==(root<<16));
            assert(mem.get(ep+4)==((8u<<16)|38) && mem.get(ep+8)==(iova(control)|1));
            copy(outCtx,ctx);
            copy(outCtx+stride,ep);
            mem.put(outCtx+12,(2u<<27)|3);
            mem.put(outCtx+stride,1);
            active=true;
            if (problem==RootFault::TT) mem.put(outCtx+8,1);
            if (problem==RootFault::Dirty) mem.put(dcbaa+16,iova(0x18000));
        } else if (kind==13) {
            assert(speed==hid::Full && !evaluated++ && flags==2 && !configs);
            assert((mem.get(ep+4)>>16)==device.mps && mem.get(ep+8)==(iova(control+48)|1));
            if (problem!=RootFault::PacketIgnored) mem.put(outCtx+stride+4,mem.get(ep+4));
        } else {
            assert(kind==12 && !configs++ && !mem.get(ctx+8) && mem.get(ctx+4)==(root<<16));
            assert((mem.get(ctx)&0x7ffffff)==speed<<20);
            unsigned expected=1;
            for (unsigned i=0;i<device.bootCount;++i) {
                const auto dci=2*(device.endpoints[i]&15)+1,src=ctx+stride*dci,dst=outCtx+stride*dci;
                expected|=1u<<dci;
                assert(mem.get(src+4)==((8u<<16)|(7u<<3)|6) && mem.get(src)==(6u<<16));
                const unsigned base=0x19200+i*0x200;
                assert(mem.get(src+8)==(iova(base)|1) && !mem.get(src+12));
                copy(dst,src);
                mem.put(dst,mem.get(dst)|1);
                in[i].init(base,32);
            }
            assert(flags==expected);
            copy(outCtx,ctx);
            mem.put(outCtx+12,(3u<<27)|3);
        }
        eventFor(off,0);
    }
    void controlRoot() {
        assert(active && !disabled);
        const unsigned head=ctl.take(mem),arg=mem.get(head),pair=mem.get(head+4);
        const unsigned n=pair>>16,idx=pair&65535;
        assert((mem.get(head+12)&~1u)==(0x840u|(n?0x30000u:0u)));
        if (n) {
            const unsigned td=ctl.take(mem);
            assert(mem.get(td)==iova(buffer) && !mem.get(td+4) && mem.get(td+8)==n);
        }
        const auto done=ctl.take(mem);
        assert((mem.get(done+12)&~1u)==(n?0x1020u:0x11020u));
        assert(!mem.get(done) && !mem.get(done+4) && !mem.get(done+8));
        if (arg==0x01000680) {
            assert(!idx && (n==8 || n==18) && !sets);
            mem.put(buffer,0x02000112);
            mem.put(buffer+4,(device.mps<<24)|(device.association?0x0102ef:0));
            if (problem==RootFault::WrongDevice) data[buffer+4]=9;
            if (n==18) {
                assert((mem.get(outCtx+stride+4)>>16)==device.mps);
                mem.put(buffer+8,problem==RootFault::BadId?0x55010000:0x55010042);
                data[buffer+17]=1;
            }
        } else if (arg==0x02000680) {
            assert(!sets && checked && !idx && (n==9 || n==device.cfg[2]) && n<=128);
            memcpy(data+buffer,device.cfg,n);
        } else if (arg==0x880) {
            assert(!idx && n==1 && checked);
            data[buffer]=uint8_t(devConfig);
            if (problem==RootFault::InitialConfig || (problem==RootFault::BadRelease && releases))
                data[buffer]=1;
            if (problem==RootFault::MissingConfig && sets) data[buffer]=0;
        } else if (arg==0x10900) {
            assert(!n && !idx && checked && configs && !sets++);
            devConfig=1;
        } else if (arg==0x900) {
            assert(!n && !idx && devConfig && !releases++);
            devConfig=0;
        } else if (arg==0x22000681) {
            assert(devConfig && protocols<device.bootCount);
            device.descriptor(idx,n,data+buffer);
        } else {
            assert((arg==0xb21 || arg==0x10b21) && !n && devConfig && protocols<device.bootCount);
            assert((arg>>16)==unsigned(device.enhanced && idx==device.mouseInterface()));
            if (arg>>16) { assert(device.reportReads); ++device.reportProtocols; }
            assert(idx==device.interfaceIds[protocols++]);
        }
        mem.put(outCtx+stride+8,iova(control+16*ctl.position)|1);
        eventFor(done+(problem==RootFault::WrongControl?16:0),1);
    }
    void inputRoot(unsigned dci) {
        assert(devConfig && protocols==device.bootCount && !disabled);
        unsigned i=0;
        while (i<device.bootCount && 2*(device.endpoints[i]&15)+1!=dci) ++i;
        assert(i<device.bootCount);
        const auto td=in[i].take(mem);
        const auto buf=0x19800+64*i;
        assert(mem.get(td)==iova(buf) && !mem.get(td+4) && mem.get(td+8)==8);
        assert((mem.get(td+12)&~1u)==0x424);
        if (in[i].position>1 || problem==RootFault::Empty) return;
        ++reportsQueued;
        const bool mouse=dci==5;
        mem.put(buf,mouse?0x00100a01:0x00040002);
        const auto code=mouse?13u:1u;
        if (mouse && device.enhanced) {
            mem.put(buf,0xf00a1907);
            data[buf+4]=0xff;
        }
        push(iova(td)+(problem==RootFault::BadEvent?16:0),0,(code<<24)|(mouse?(device.enhanced?3u:5u):0u),
             (1u<<24)|(dci<<16)|(32u<<10)|1);
        switch (problem) {
            case RootFault::Removed: reg(selected)&=~1u;break;
            case RootFault::OverCurrent: reg(selected)|=8;break;
            case RootFault::Changed: reg(selected)|=1u<<17;break;
            case RootFault::Late: reg(selected)^=0xc00;break;
            default: break;
        }
    }
    bool writeHost(uint64_t pa,uint32_t value) {
        assert(pa>=0xa600000 && pa<0xa608000 && !locked && lease);
        const auto off=unsigned(pa-0xa600000);
        if (!permitPower) assert(off==op && value==0);
        order.observe(off,value,barriers,5);
        if (off==op && value) return startController();
        if (off==db || off==db+4) {
            assert(running && cable && !disabled && !mem.get(dcbaa+16));
            if (bells<2) return upstream::Bus::store32(off,value);
            ++nwrite;++bells;
            if (off==db) { assert(!value);executeRoot(); }
            else if (value==1) controlRoot();
            else inputRoot(value);
            return true;
        }
        assert(off!=db+8 && off!=db+12 && off!=db+16 && off!=db+20);
        bool ok=upstream::Bus::store32(off,value);
        if (off==selected && (value&16)) reg(selected)=0x200203|(speed<<10);
        if (off==op && !value && problem==RootFault::NoHalt) reg(op+4)=0;
        return ok;
    }
    void refuseGeometry() {
        Worker worker{*this};
        BoardHost b(*this,static_cast<WireIo &>(*this),stream,{1,2},window,cfg,Link::Usb2,Wiring::UtmiOnly);
        auto r=b.runHid(worker,true);
        assert(r.result==Result::Geometry && !r.touched && !nwrite);
    }
    Report test(bool source=true,unsigned limit=100) {
        reports.clear();
        Worker worker{*this};
        worker.limit=limit;
        worker.baseMs=clockBase;
        BoardHost b(*this,static_cast<WireIo &>(*this),stream,{1,2},window,cfg,Link::Usb2,Wiring::UtmiOnly);
        const auto r=b.runHid(worker,source);
        assert(!b.run().touched && !running && peak<=100 && !locked && !handoff);
        if (problem!=RootFault::NoHalt) assert(r.halted && maps==2);
        if (r.result!=Result::DirectInput) assert(!r.directKbps && !r.directConfig);
        assert(!r.linkMbps && !r.config.number && !r.details.ports && !r.trace.ports);
        assert(!children.assigned && !children.markedHub && liveObjects==1);
        return r;
    }
};
static void directRootTests() {
    static_assert(unsigned(Result::DirectInput)==22 && unsigned(Result::Hub)==15,"sysctl ABI");
    for (unsigned stride:{32u,64u}) for (unsigned flip:{0u,1u}) {
        for (unsigned speed:{hid::Low,hid::Full}) {
            for (unsigned combo=1;combo<=(speed==hid::Low?3u:4u);++combo) {
                RootInput m(stride,speed,flip,combo);
                const auto r=m.test();
                assert(r.result==Result::DirectInput && r.inputs==m.device.bootCount);
                assert(r.directKbps==(speed==hid::Low?1500u:12000u) && r.directConfig==1);
                assert(!r.configurationUnresolved && !r.inputError && m.peak==100);
                assert(r.keyboardReports==unsigned(combo!=2) && r.mouseReports==unsigned(combo!=1));
                assert(m.sets==1 && m.configs==1 && m.evaluated==unsigned(speed==hid::Full));
                assert(m.disabled && m.releases==1 && m.protocols==r.inputs && reports.size()==2*r.inputs);
                for (unsigned i=0;i<r.inputs;++i) {
                    assert(!reports[i].empty() && reports[i][0]);
                    for (auto v:reports[i+r.inputs]) assert(!v);
                }
                m.order.finish(m.event);
            }
            {
                RootInput m(stride,speed,flip,2);
                m.device.wheel();
                const auto r=m.test();
                assert(r.result==Result::DirectInput && r.mouseReports==1 && m.device.reportReads==1);
                assert(m.device.reportProtocols==1 && reports.size()==2);
                assert(reports[0]==std::vector<uint8_t>({25,10,0xf0,0xff}) && reports[1]==std::vector<uint8_t>(4));
            }
            RootInput denied(stride,speed,flip,1,RootFault::None,false);
            assert(denied.test(false).result==Result::Speed && !denied.bells && !denied.sets);
        }
    }
    for (unsigned rate:{hid::Full,hid::Low}) for (unsigned mode=0;mode<4;++mode) {
        RootInput m(64,rate,0,2);
        constexpr auto e=RootInput::ext;
        for (unsigned i=48;i>=28;i-=4) m.reg(e+i)=m.reg(e+i-12);
        m.reg(e)=0x02000702;
        m.reg(e+8)=0x30000101;
        m.reg(e+16)=0x01e00023;
        m.reg(e+20)=0x000c0021;
        m.reg(e+24)=0x05dc0012;
        if (mode==1) m.reg(e+8)=0x10000101; // HS-only
        if (mode==2) m.reg(e+24)=0x000c0021; // alias
        if (mode==3) m.reg(e+20)=0x000d0021; // wrong mantissa
        if (mode<2) {
            const auto r=m.test();
            assert(r.result==(mode?Result::Speed:Result::DirectInput));
            if (mode) assert(!m.bells && !m.sets);
        } else {
            m.refuseGeometry();
        }
    }
    using F=RootFault;
    for (auto f:{F::Dirty,F::TT,F::WrongMps,F::BadId,F::WrongDevice,F::OverBudget,F::BadSize,F::Bulk,
                 F::InitialConfig,F::PacketIgnored,F::WrongControl,F::MissingConfig,F::Late,F::Removed,
                 F::OverCurrent,F::Changed,F::BadEvent,F::BadRelease,F::NoHalt}) {
        RootInput m(64,hid::Full,1,1,f);
        const auto r=m.test();
        assert(r.result!=Result::DirectInput && !r.directKbps && !r.directConfig);
        if (f==F::NoHalt) {
            assert(!r.halted && r.result==Result::Retain && m.disabled);
        } else if (f==F::BadRelease) {
            assert(m.releases && !m.disabled && r.configurationUnresolved);
        } else if (f==F::Removed || f==F::OverCurrent || f==F::Changed || f==F::BadEvent || f==F::Late) {
            assert(r.configurationUnresolved && !m.releases && !r.keyboardReports && !m.disabled);
            assert(reports.size()==1 && reports[0]==std::vector<uint8_t>(8));
        } else if (f==F::MissingConfig) {
            assert(r.configurationUnresolved && !m.releases && !m.protocols && reports.empty());
        } else assert(!m.sets && !r.inputs && !m.protocols && reports.empty());
    }
    for (unsigned mps:{8u,16u,32u,64u}) {
        RootInput m(32,hid::Full,1,2,F::Empty);
        m.device.mps=mps;
        auto r=m.test();
        assert(r.result==Result::DirectInput && r.inputs==1 && !r.mouseReports);
        assert(m.evaluated==unsigned(mps!=8) && !m.reportsQueued);
    }
    {
        RootInput m(32,hid::Low,0,2);
        assert(m.test(true,99).result==Result::Power && !m.sets && m.peak==100);
    }
    {
        RootInput m(64,hid::Full,1,3);
        m.revoke=450;
        auto r=m.test();
        assert(r.result==Result::Changed && r.inputs==2 && r.configurationUnresolved);
        assert(!m.disabled && m.cut && m.nwrite==m.cut+1 && !m.releases && reports.size()==4);
    }
    {
        RootInput m(32,hid::Low,0,2);
        m.flipOnExit=true;
        auto r=m.test();
        assert(r.result==Result::Changed && m.disabled && m.releases);
    }
}
