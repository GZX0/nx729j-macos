#include "NxBulkOnly.h"
#include "nx729j_bot_fixture.h"
using namespace nx_usb::bot;
struct Wire {
    Stick stick{};
    unsigned fail=0,corrupt=0,stage=0;
    uint8_t data[16384]{},status[13]{};
    bool busy=false;
    bool settle() {return !busy;}
    Reply exchange(const Cbw &cbw) {
        assert(cbw.valid(stick.tag+1));
        stick.begin(cbw.p,sizeof cbw.p);
        if (stick.tag==fail) return {};
        if (stick.count) stick.in(data,stick.count);
        stick.in(status,13);
        if (corrupt && stick.tag==stage) status[corrupt-1]^=2;
        return {data,status};
    }
    unsigned run(bool ok) {
        Trace t{};
        Session s(*this,t);
        assert(s.run()==ok && t.verified()==ok);
        assert(!s.run());
        if (ok) assert(stick.disk.payload==128 && !stick.pending && stick.tag>=15 && t.answers==stick.tag);
        return stick.tag;
    }
};
int main() {
    uint8_t device[18]={18,1,0,3,0,0,0,9,0x09,0x12,1,0,0,0,0,0,0,1};
    assert(Config::device(device,4) && !Config::device(device,5));
    device[2]=16;assert(Config::device(device,5));device[4]=9;assert(!Config::device(device,5));
    for (unsigned i=0;i<=1;++i) {
        uint8_t cfg[44]{},h[9]{};
        Stick::descriptor(cfg,i); memcpy(h,cfg,9);
        Config info{};
        assert(Config::parse(h,cfg,info) && info.in.target==3 && info.out.target==4 &&
               info.in.burst==7 && info.out.burst==15 && info.ma==400);
        for (unsigned pos=0;pos<44;++pos) {
            if (pos==17) continue;
            cfg[pos]^=0x40;
            assert(!Config::parse(h,cfg,info));
            cfg[pos]^=0x40;
        }
        cfg[16]=0x62;
        assert(!Config::parse(h,cfg,info));
        h[8]=63;assert(!Config::header(h));
    }
    Cbw cbw{};
    assert(!cbw.make(Cbw::Read,1,42,33) && !cbw.make(Cbw::Read,1,UINT32_MAX,1) &&
           !cbw.make(Cbw::Op(0x2a),1) && cbw.make(Cbw::Read,3,0x12345678u,2));
    for (auto &b:cbw.p) {
        b^=0x40;
        if (&b<&cbw.p[17] || &b>&cbw.p[20]) assert(!cbw.valid(3));
        b^=0x40;
    }
    Wire w{};
    w.stick.attentions=2;
    const auto n=w.run(true);
    assert(n==21);
    for (unsigned i=1;i<=n;++i) {
        Wire d{};d.stick.attentions=2;d.fail=i;
        assert(d.run(false)==i);
        for (unsigned j=1;j<=13;++j) {
            Wire t{}; t.stick.attentions=2; t.corrupt=j;t.stage=i;
            assert(t.run(false)==i);
        }
    }
    for (unsigned fault=1;fault<=Stick::Data;++fault) {
        Wire d{};d.stick.attentions=1;d.stick.fault=Stick::Fault(fault);d.run(false);
    }
    Wire denied{};denied.stick.attentions=3;denied.run(false);
    Wire wait{};wait.stick.attentions=1;wait.busy=true;wait.run(false);
    return 0;
}
