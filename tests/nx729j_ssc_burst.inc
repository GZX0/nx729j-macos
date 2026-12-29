// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host only. Floating point is used here to construct wire samples and
// verify the driver's integer-only conversion independently.
using nx_qsh::Burst;
using nx_qsh::Reading;
using nx_qsh::Posture;
using nx_qsh::Samples;
using nx_qsh::Message;
void decodeTests() {
    int32_t converted=0;
    uint32_t seed=92817;
    for (unsigned i=0;i<200000;++i) {
        seed=seed*1664525u+1013904223u;
        const bool ok=nx_qsh::milli(seed,converted);
        if ((seed&0x7f800000)==0x7f800000) { assert(!ok); continue; }
        float source;
        memcpy(&source,&seed,4);
        double scaled=double(source)*1000;
        if (scaled>=2147483647.5 || scaled<=-2147483647.5) assert(!ok);
        else assert(ok && converted==int32_t(scaled+(scaled<0?-0.5:0.5)));
    }
    for (unsigned bits=0;bits<2;++bits) {
        assert(nx_qsh::milli(fbits(bits?-0.0625f:0.0625f),converted));
        assert(converted==(bits?-63:63));
    }
    Reading out{};
    auto parse=[&](unsigned k,const Bytes &b) {
        return Reading::parse({k==1?769u:1025u,100,b.data,b.n},k,out);
    };
    assert(parse(0,reading(0)) && out.xyz[0]==150250);
    assert(parse(1,reading(1)) && out.xyz[0]==1);
    assert(parse(2,reading(2)) && out.xyz[0]==-9810 && out.xyz[1]==0);
    assert(parse(3,reading(3)) && out.xyz[0]==-250 && out.xyz[1]==500 && out.xyz[2]==125);
    assert(parse(4,reading(4)) && out.xyz[0]==30000 && out.xyz[1]==-25000);
    assert(parse(5,reading(5)) && out.xyz[0]==1013250);
    assert(!parse(0,reading(2)) && out.kind==6);
    assert(!parse(0,vector(-0.01f,0,0,1)));
    assert(!parse(0,vector(250001,0,0,1)));
    assert(!parse(0,vector(250001,0,0,1,false)));
    assert(!parse(5,vector(100000,0,0,1)));
    assert(!parse(5,vector(0,0,0,1)));
    assert(!parse(2,vector(0,0,5000)));
    assert(!parse(2,vector(0,0,0,2)));
    assert(!parse(2,vector(0,0,0,3,true,0)));
    assert(!parse(2,vector(0,0,0,3,true,4)));
    auto raw=reading(2); raw.field(2,1);
    assert(!parse(2,raw));
    raw=reading(2); raw.byte(13); raw.fixed(0,4);
    assert(!parse(2,raw));
    raw=reading(2); raw.data[1]=11;
    assert(!parse(2,raw));
    raw=reading(2); raw.data[4]=128; raw.data[5]=127;
    assert(!parse(2,raw));
    raw=reading(2); raw.n-=2;
    assert(!parse(2,raw));
    raw=reading(1); raw.field(1,1);
    assert(!parse(1,raw));
    raw=reading(1); raw.data[1]=2;
    assert(!parse(1,raw));
    raw=reading(1); raw.data[1]=0;
    assert(parse(1,raw) && !out.xyz[0]);
    assert(!Reading::parse({769,0,raw.data,raw.n},1,out));
    assert(!Reading::parse({1025,10,raw.data,raw.n},1,out));
    assert(!Reading::parse({1031,10,raw.data,raw.n},1,out));
    for (unsigned i=0;i<7;++i) {
        Bytes b{};
        b.field(3,2); b.field(1,0);
        if (i==1) { b.byte(21); b.fixed(0,4); }
        if (i==2) b.field(2,uint64_t(UINT32_MAX)+1);
        if (i==3) { b.field(2,1); b.field(2,1); }
        if (i==4) b.field(2,0);
        if (i==5) b.field(2,UINT32_MAX);
        if (i==6) { b.field(2,0); b.field(3,3); }
        const bool ok=(i==4 || i==5);
        assert(parse(1,b)==ok);
        assert(!ok || (!out.xyz[0] && !out.xyz[1] && !out.xyz[2] && out.accuracy==2));
    }
    for (unsigned direction=0;direction<6;++direction) {
        Posture p{};
        Reading r{2,3,19200000,{}};
        r.xyz[direction/2]=(direction&1)?-9800:9800;
        for (unsigned i=0;i<3;++i) {
            assert(!p.stable);
            p.add(r); r.ticks+=1920000;
        }
        assert(unsigned(p.stable)==1+direction);
        r.xyz[(direction/2+1)%3]=5400;
        p.add(r);
        assert(!p.stable);
    }
    Posture p{};
    Reading r{2,3,1000,{0,0,9800}};
    p.add(r); p.add(r);
    assert(!p.hits);
    r.xyz[0]=9800; p.add(r); assert(!p.hits);
    r.xyz[0]=0;
    r.accuracy=1; p.add(r); assert(!p.hits);
    r.accuracy=2;
    for (unsigned i=0;i<5;++i) { r.ticks+=100; p.add(r); }
    assert(!p.stable); // only a fraction of a millisecond has elapsed
    r.ticks+=19200000*4; p.add(r);
    assert(!p.stable && p.hits==1);
}

struct SscTrial {
    Rig rig;
    Burst b{};
    Bytes emitted{};
    unsigned writes=0, calls=0;
    int code=0;
    SscTrial() {
        assert(poll(1).phase==Burst::Off && !writes);
        rig.discover();
        assert(!poll().running() && !writes && Burst::options(rig.s.view,b.view,rig.now)==63);
    }
    Burst::View poll(unsigned which=0,bool room=true,bool healthy=true) {
        return b.poll(&rig.ap,rig.s,rig.now,healthy,room,which,[&](const uint8_t *data,uint32_t n) {
            ++calls;
            if (code) return code;
            emitted.n=0; emitted.add(data,n); ++writes;
            return int(QcomGlinkOk);
        });
    }
    void send(const Bytes &frame,unsigned delta=0) {
        const unsigned before=calls;
        b.receive(rig.now,0x5203+b.view.kind+delta,2,24,frame.data,frame.n);
        assert(before==calls);
    }
    void check(unsigned k,bool disable) {
        Bytes q=trialRequest(k,100+k,disable),w{};
        w.fixed(1,4); w.fixed(1,4); w.fixed(1,4); w.fixed(0x5203+k,4);
        w.fixed(0,4); w.fixed(q.n,4); w.fixed(2,4); w.fixed(24,4);
        w.add(q.data,q.n); while (w.n%4) w.byte(0);
        assert(emitted.n==w.n && !memcmp(w.data,emitted.data,w.n));
    }
    void closed(unsigned k) const {
        Bytes w{};
        w.fixed(1,4); w.fixed(6,4); w.fixed(1,4); w.fixed(0xfffffffe,4);
        w.fixed(0,4); w.fixed(20,4); w.fixed(2,4); w.fixed(0xfffffffe,4);
        w.fixed(6,4); w.fixed(1,4); w.fixed(0x5203+k,4); w.fixed(0,8);
        assert(emitted.n==w.n && !memcmp(w.data,emitted.data,w.n));
    }
};

void physicalConfigTests() {
    for (unsigned k=0;k<6;++k) {
        Rig r;
        r.discover();
        nx_qsh::Target target{};
        assert(r.s.target(r.now,k,target));
        auto input=[&](Samples &s,const Bytes &cfg,bool readingFirst=false) {
            Bytes pb{};
            pb.blob(1,suid(100+k));
            if (readingFirst) pb.blob(2,event(k==1?769:1025,reading(k)));
            pb.blob(2,event(768,cfg));
            auto raw=ind(pb);
            Message m{};
            assert(Message::parse(raw.data,raw.n,1,m));
            return s.append(m,target,r.now);
        };
        for (unsigned err=0;err<13;++err) {
            Bytes cfg{};
            Samples s{};
            const uint32_t bad[]={fbits(-1),0x7f800000u,0x7fc00000u,0x41700001u,
                                  fbits(25),fbits(0),fbits(0.5f),fbits(1),fbits(15)};
            if (err<9) { cfg.byte(13); cfg.fixed(bad[err],4); }
            if (err==9) cfg.field(1,10);
            if (err==10) { cfg.byte(13); cfg.fixed(fbits(1),4); cfg.byte(13); cfg.fixed(fbits(1),4); }
            if (err==11) { cfg.byte(13); cfg.fixed(0,3); }
            const bool pass=err==12 || err==7 || err==8 || (k<2 && (err==5 || err==6));
            assert(input(s,cfg,true)==pass);
            assert(s.count==unsigned(pass) && s.config.reported==(pass && err!=12));
            assert(!s.config.reported || s.config.rate==bad[err]);
        }
        Samples s{};
        Bytes a{},b{};
        a.field(2,3); a.byte(13); a.fixed(fbits(10),4);
        b.byte(13); b.fixed(fbits(12.5f),4);
        assert(input(s,a) && input(s,a) && !s.count && s.config.reported);
        assert(!input(s,b,true) && !s.count && s.config.rate==fbits(10));
        for (unsigned bad=0;bad<12;++bad) {
            Samples fresh{};
            Bytes full{},packed{};
            full.byte(13); full.fixed(fbits(10),4);
            full.field(2,bad==1?uint64_t(UINT32_MAX)+1:UINT32_MAX);
            full.byte(29); full.fixed(bad==2?0xff800000u:fbits(-9.8f),4);
            packed.fixed(bad==3?0x7fc00000u:fbits(9.8f),bad==4?3:4);
            full.blob(3,packed);
            full.byte(37); full.fixed(bad==5?0x7f800000u:fbits(0.01f),4);
            if (bad==6) full.field(5,1);
            else full.text(5,"low");
            full.field(6,1); full.field(7,bad==7?2:1); full.field(8,bad==8?3:0);
            full.field(9,0); full.field(10,UINT64_MAX);
            full.field(11,37); // opaque extension
            if (bad==9) full.field(9,0);
            if (bad==10) full.field(3,0);
            if (bad==11) full.text(5,"other");
            assert(input(fresh,full,true)==!bad);
            assert(fresh.config.reported==!bad && fresh.count==unsigned(!bad));
        }
    }
    for (unsigned early=0;early<2;++early) {
        SscTrial s;
        assert(s.poll(3).phase==Burst::Arming);
        if (!early) s.send(ack(1));
        Bytes rate{}; rate.byte(13); rate.fixed(fbits(50),4);
        s.send(report(102,768,rate));
        if (early) {
            assert(s.poll().phase==Burst::Arming && s.writes==1 && !s.b.view.count);
            s.send(ack(1));
        }
        assert(s.poll().phase==Burst::Stopping);
        s.check(2,true);
        s.send(ack(2));
        auto v=s.poll();
        assert(v.phase==Burst::Failed && v.error==Burst::Invalid && !v.count && !v.uncertain &&
               v.stopped && v.closed && s.writes==3);
        s.closed(2);
    }
}

void sampleTests() {
    SscTrial s;
    assert(!s.poll(0).running() && !s.poll(7).running() && !s.poll(1,false).running() && !s.calls);
    for (unsigned k=0;k<6;++k) {
        assert(s.poll(k+1).phase==Burst::Arming);
        s.check(k,false);
        s.send(ack(9),1);
        s.rig.now+=25;
        if (k&1) s.send(ack(1));
        Bytes frame{};
        frame.blob(1,suid(100+k));
        frame.blob(2,event(768,{})); // configuration preceding data, not a lookup event
        frame.blob(2,event(k==1?769:1025,reading(k)));
        s.send(ind(frame));
        if (!(k&1)) {
            assert(s.poll().phase==Burst::Arming);
            s.send(ack(1));
        }
        assert(s.b.view.phase==Burst::Collecting && !s.b.view.count);
        if (k==2) {
            for (unsigned j=1;j<3;++j) {
                assert(s.poll().phase==Burst::Collecting);
                s.rig.now+=100;
                Bytes pb{}; pb.blob(2,event(1025,reading(k),19200000+j*1920000)); pb.blob(1,suid(102));
                s.send(ind(pb));
            }
        }
        assert(s.poll().phase==Burst::Stopping && !s.b.view.count && !s.b.view.fresh(s.rig.now));
        s.check(k,true);
        s.rig.now+=25;
        s.send(ack(2));
        assert(s.b.view.stopped && s.b.view.phase==Burst::Closing && !s.b.view.count);
        auto v=s.poll();
        assert(v.phase==Burst::Ready && !v.uncertain && v.closed && v.stopped);
        assert(v.count==(k==2?3u:1u) && v.axis==(k==2?Posture::XNegative:Posture::Unknown));
        assert(v.fresh(s.rig.now) && v.fresh(v.received+9999) && !v.fresh(v.received+10000));
        assert(!v.fresh(v.received-1));
        assert(v.sample.kind==k && v.sample.ticks);
        s.closed(k);
        assert(!s.poll(k+1).running() && s.writes==3*(k+1));
        assert(s.b.view.attempted==(1u<<(k+1))-1);
    }
    assert(!Burst::options(s.rig.s.view,s.b.view,s.rig.now));
    s.b.interrupt();
    assert(!s.b.view.count && !s.b.view.uncertain && s.b.view.phase==Burst::Failed);
    SscTrial x;
    x.rig.now+=26000;
    assert(!x.poll(1).running() && !x.calls);
    SscTrial y;
    y.rig.ap.local[0].port=0x5203; y.rig.ap.local_count=1;
    assert(y.poll(1).phase==Burst::Failed && !y.writes);
    uint8_t out[64]{};
    assert(!qcom_qrtr_pack_client(&s.rig.ap,out,sizeof out,0x5203,24,out,UINT32_MAX));
    assert(!qcom_qrtr_pack_client(&s.rig.ap,out,51,0x5203,0,nullptr,0));
    assert(!qcom_qrtr_pack_client(&s.rig.ap,out,64,0x5203,24,nullptr,1));
    assert(!qcom_qrtr_pack_client(&s.rig.ap,out,64,0x5203,0,out,0));
}

void burstFaults() {
    for (unsigned early=0;early<2;++early) {
        SscTrial s;
        assert(s.poll(1).phase==Burst::Arming);
        if (!early) s.send(ack(1));
        s.rig.ap.local_count=1;
        s.rig.ap.local[0].port=0x5204;
        if (early) { assert(s.poll().phase==Burst::Arming); s.send(ack(1)); }
        assert(s.poll().phase==Burst::Stopping);
        s.check(0,true); s.send(ack(2));
        const auto v=s.poll();
        assert(!v.uncertain && v.closed && !v.count && v.stopped && v.error==Burst::Busy);
        s.closed(0);
    }
    // A stale Survey::Complete must not suffice for any send, even if
    // the router changed between discovery and this worker invocation.
    for (unsigned stage=0;stage<=5;++stage) for (unsigned fault=0;fault<7;++fault) {
        SscTrial x;
        if (stage>=1) assert(x.poll(1).phase==Burst::Arming);
        if (stage>=2) { x.send(ack(1)); x.send(report(100,1025,reading(0))); }
        if (stage>=3) assert(x.poll().phase==Burst::Stopping);
        if (stage>=4) x.send(ack(2));
        if (stage>=5) assert(x.poll().fresh(x.rig.now));
        auto &ap=x.rig.ap;
        if (fault==0) ap.remote_count=0;
        if (fault==1) ap.remote[0].instance=0x101;
        if (fault==2) ap.remote[0].service=0x42;
        if (fault==3) ap.remote[0].port=25;
        if (fault==4) { ap.remote[1]=ap.remote[0]; ap.remote[1].service=64; ap.remote_count=2; }
        if (fault==5) { ap.local[0].port=0x5203; ap.local_count=1; }
        if (fault==6) ap.remote_count=QCOM_QRTR_MAX_REMOTE;
        const unsigned before=x.calls;
        const auto v=x.poll(stage?0:1);
        assert(before==x.calls && !v.fresh(x.rig.now) && !v.count && !v.running());
        if (stage) {
            assert(v.phase==Burst::Failed && v.uncertain==(stage<4));
            assert(x.b.clean()==(stage==5));
        }
    }
    // A successful stop is insufficient to publish if the release
    // cannot be sent. A blocked transport may drain before the deadline.
    for (unsigned fault=0;fault<3;++fault) {
        SscTrial x;
        assert(x.poll(1).phase==Burst::Arming);
        x.send(ack(1)); x.send(report(100,1025,reading(0)));
        assert(x.poll().phase==Burst::Stopping);
        x.send(ack(2));
        x.code=fault==0?QcomGlinkArgument:QcomGlinkAgain;
        if (fault) {
            assert(x.poll().phase==Burst::Closing && !x.b.view.count);
            x.rig.now+=fault==1?4000:3999;
            if (fault==2) x.code=0;
        }
        const auto v=x.poll();
        assert(v.stopped && !v.uncertain);
        if (fault==2) {
            assert(v.closed && v.fresh(x.rig.now) && x.b.clean() && x.writes==3);
            continue;
        }
        assert(v.phase==Burst::Failed && !v.count && !v.closed && !v.fresh(x.rig.now));
        assert(!x.b.clean() && v.error==(fault?Burst::Timeout:Burst::ReleaseFailed));
        const auto calls=x.calls;
        x.b.discard();
        assert(!Burst::options(x.rig.s.view,x.b.view,x.rig.now));
        assert(x.poll(2).phase==Burst::Failed && x.calls==calls && x.writes==2);
    }
    for (unsigned fault=0;fault<16;++fault) {
        SscTrial x;
        if (!fault) x.code=QcomGlinkAgain;
        auto v=x.poll(1);
        if (!fault) {
            assert(v.error==Burst::Busy && !v.uncertain && !x.writes && !x.poll(1).running());
            continue;
        }
        assert(v.phase==Burst::Arming && x.writes==1);
        if (fault==1) x.rig.now+=1000;
        else if (fault==2) x.send(ack(1,cookie,1));
        else if (fault==3) x.send(ack(3));
        else if (fault==4) { x.send(report(101,1025,reading(0))); x.rig.now+=1000; }
        else if (fault==5) x.send(report(100,1025,reading(0))), x.send(ack(1,cookie+1));
        else if (fault==6) { x.rig.s.interrupt(); }
        else if (fault==7) { x.rig.ap.remote_node=3; }
        else if (fault==8) { --x.rig.now; }
        else if (fault==9) { x.b.interrupt(); }
        else {
            x.send(ack(1));
            if (fault!=10) x.send(report(100,1025,reading(0)));
            if (fault==10) x.rig.now+=2000;
            if (fault==11) x.send(report(100,1025,reading(0))); // timestamp replay
            if (fault==12) {
                x.code=QcomGlinkAgain;
                assert(x.poll().phase==Burst::Collecting && x.writes==1);
                x.rig.now+=2500; x.poll();
                x.code=0;
            } else {
                assert(x.poll(0,fault!=13).phase==Burst::Stopping);
                x.check(0,true);
                if (fault==14) x.rig.now+=1000;
                else if (fault==15) x.send(ack(2,cookie+1));
                else x.send(ack(2));
            }
        }
        v=x.poll();
        assert(v.phase==Burst::Failed && v.error && !v.count && !v.fresh(x.rig.now));
        if (fault==10 || fault==11 || fault==13) {
            assert(!v.uncertain && v.stopped && v.closed && x.writes==3);
            assert(v.error==(fault==10?Burst::NoSample:fault==11?Burst::Invalid:Burst::Busy));
        } else {
            const unsigned before=x.calls;
            assert(v.uncertain && !v.stopped && !x.poll(2).running() && x.calls==before);
        }
    }
}
