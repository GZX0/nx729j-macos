// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include "NxQupDevices.h"
#include "nx729j_accessory_model.h"
using namespace nx_qup;
using R=Report;

struct Model {
    const Port &port;
    uint64_t time=100, nonce=0;
    unsigned revocation=0, step=0, writes=0, failWrite=0, reads=0, failRead=0;
    unsigned gccVotes=0x80000000u, root=0, off=1u<<31, initialPads=0;
    unsigned cmd=0, dfs=0, cfgReads=0, flipAt=0;
    unsigned words[0x2008/4]{}, data[2]{},sent=0,received=0;
    bool prepared=false,connected=false,local=false,changed=false;
    bool denied=false,late=false,holdBranch=false,peer=false,wrongPad=false,stuck=false;
    bool badRx=false,rxTooLong=false,missing=false,stalled=false,uncancelled=false;
    bool sentAfterRevoke=false,revoked=false,clockStalled=false;
    explicit Model(unsigned id):port(ports[id==loop?0:id-1]) {
        words[0x68/4]=port.uart()?0x247:0x311;
        words[0xe24/4]=words[0xe28/4]=0x20100000;
        words[0x268/4]=0x21;
        words[0x280/4]=0x13;
        words[0x48/4]=0x30;
    }
    bool live() {
        if (++step==revocation) revoked=true;
        return !revoked;
    }
    bool irq(unsigned id,unsigned op,uint64_t &key) {
        assert(id==port.id && prepared);
        if (op==1) {
            assert(!key && !nonce);
            if (denied) return false;
            nonce=key=0x718ab2;
        } else {
            assert(key==nonce && key && (op==2 || op==3));
            if (op==3) {
                assert(!revoked && (!writes || !(gccVotes&port.bit)) && off);
                nonce=key=0;
            }
        }
        return true;
    }
    bool open(const Port &p) { assert(&p==&port && !prepared); prepared=true; return true; }
    unsigned pad(unsigned gpio,unsigned offset) {
        assert(prepared && nonce && !revoked && gpio!=80 && gpio!=82);
        if (offset) { assert(gpio==81 && offset==4); return wrongPad; }
        ++initialPads;
        if (!port.uart()) return gpio==port.first && wrongPad?1:7;
        assert((gpio>=76 && gpio<=79) || gpio==81);
        return gpio==78?3:1;
    }
    unsigned gcc(unsigned a) {
        assert(prepared && nonce && !revoked);
        if (a==port.vote()) return gccVotes;
        if (a==port.halt) return off;
        if (a==port.root+4) {
            if (++cfgReads==flipAt) root^=1u<<20;
            return root;
        }
        if (a==port.root) return cmd;
        if (!port.hub() && a==port.root+20) return dfs;
        if (port.uart() && a==0x52018) return 1;
        if (port.uart() && a==port.root+8) return 384;
        if (port.uart() && a==port.root+12) return ~(15625u-384);
        if (port.uart() && a==port.root+16) return ~15625u;
        if (port.hub()) assert(a==0x23140 || a==0x23144);
        else assert(a==0x233d4 || a==0x233d0 || a==0x233cc || a==0x23004);
        if (late && !(gccVotes&port.bit)) return 1u<<31;
        if (a==0x23140 || a==0x233d0) return (1u<<31)|2u; // auto gate
        return 0;
    }
    bool vote(unsigned a,unsigned drop,unsigned set) {
        assert(prepared && nonce && a==port.vote() && (set||drop) && !(set&&drop));
        assert(!((drop|set)&~(port.shared()|port.bit)) && !(set&gccVotes) && (gccVotes&drop)==drop);
        if (revoked) sentAfterRevoke=true;
        if (set&port.bit) assert((gccVotes&port.shared())==port.shared());
        if (drop&port.shared()) assert(!(gccVotes&port.bit));
        gccVotes=(gccVotes&~drop)|set;
        if (port.bit&set && !holdBranch) off=0;
        if (port.bit&drop) off=1u<<31;
        if (peer && (set&port.bit)) gccVotes^=1u<<(port.hub()?11:6);
        return ++writes!=failWrite;
    }
    void fence() {}
    void delay(unsigned us) { if (!clockStalled) time+=us; }
    uint64_t nowUs() const { return time; }
    void active() const {
        assert(!revoked && prepared && nonce && !off);
        assert((gccVotes&(port.bit|port.shared()))==(port.bit|port.shared()));
    }
    bool connect(const Port &p,bool write) {
        active();
        assert(&p==&port && !connected && (!write || port.uart()));
        connected=true; local=write; return true;
    }
    unsigned wrapper() { active(); return 0x300a0000; }
    bool read(unsigned a,unsigned &v) {
        active();
        assert(connected && a<sizeof words && !(a&3u));
        assert(!port.hub() || (a!=0x64 && (a<0xc00 || a==0xe18 || a==0xe1c)));
        if (++reads==failRead) return false;
        if (a==0x780) {
            assert(local && sent==2 && received<2);
            v=data[received++]^unsigned(badRx);
            --words[0x804/4];
        } else v=words[a/4];
        return true;
    }
    bool write(unsigned a,unsigned v) {
        if (revoked) sentAfterRevoke=true;
        active();
        assert(connected && local && port.uart() && !(a&3) && a<0x818);
        changed=true;
        if (++writes==failWrite) return false;
        auto &status=words[0x40/4],&m=words[0x610/4],&s=words[0x640/4];
        switch (a) {
        case 0x630:
            assert(v==1u<<27 && !status && words[0x22c/4]==1 && words[0x25c/4]==2);
            assert(words[0x48/4]==(root==0x2601?0x41u:0xa1u) && words[0x4c/4]==words[0x48/4]);
            if (!stuck) status=1u<<12;
            break;
        case 0x600:
            assert(v==1u<<27 && status==4096 && words[0x270/4]==8);
            status|=1;
            break;
        case 0x270:
            assert(v==8?status==4096:v==0 && status==0);
            words[a/4]=v;
            break;
        case 0x700:
            assert(status==4097 && sent<2 && v==(sent?0x702cb196u:0x49a5c36du));
            data[sent++]=v;
            if (sent==2 && !stalled) {
                status=4096; m=1;
                if (!missing) {
                    s=1u<<27;
                    words[0x804/4]=rxTooLong?3:2;
                }
            }
            break;
        case 0x604:
            assert(v==4 && (status&1));
            status&=~1u; m=16;
            break;
        case 0x634:
            assert(v==4 && status==4096);
            if (!uncancelled) { status=0; s=16; }
            break;
        case 0x618: assert(v==m); m=0; break;
        case 0x648: assert(v==s); s=0; break;
        default:
            assert(!status && (a==0x48 || a==0x4c || a==0x7c || a==0x22c ||
                   (a>=0x254 && a<=0x2ac && a!=0x258) || (a>=0x80c && a<=0x814)));
            words[a/4]=v;
        }
        return true;
    }
};
static void checks() {
    for (unsigned n=1;n<=loop;++n) {
        Model m(n);
        auto r=execute(m,n);
        assert(r.ok() && r.echoed==(n==loop?8u:0u));
        assert(r.tx==16 && r.rx==(m.port.hub()?0u:16u));
        assert(!m.nonce && r.writes==m.writes && m.prepared && m.connected);
        assert(m.gccVotes==0x80000000u && r.taken==(m.port.bit|m.port.shared()));
        assert(m.changed==(n==loop) && r.hz==19200000 && m.off && r.version==0x300a0000);
        const Model pristine(n);
        assert(!memcmp(m.words,pristine.words,sizeof m.words));
        Model shared(n);
        const unsigned orig=shared.gccVotes|shared.port.shared()|(shared.port.hub()?1u<<11:1u<<6);
        shared.gccVotes=orig;
        assert(execute(shared,n).ok() && shared.gccVotes==orig && shared.writes==m.writes-2);
        for (unsigned i=1;i<=m.step;++i) {
            Model f(n); f.revocation=i;
            auto b=execute(f,n);
            assert(!b.ok() && !f.sentAfterRevoke && f.revoked);
            assert(bool(f.nonce)==b.retained);
        }
        for (unsigned i=1;i<=m.writes;++i) {
            Model f(n); f.failWrite=i;
            auto b=execute(f,n);
            assert(!b.ok() && b.retained && f.nonce && f.writes==i);
        }
        for (unsigned i=1;i<=m.reads;++i) {
            Model f(n); f.failRead=i;
            auto b=execute(f,n);
            assert(!b.ok() && b.retained && f.nonce && f.reads==i);
        }
        for (unsigned i=0;i<14;++i) {
            Model f(n);
            switch (i) {
                case 0:f.denied=true;break;
                case 1:f.wrongPad=true;break;
                case 2:f.gccVotes|=f.port.bit;break;
                case 3:f.root=0x100002;break;
                case 4:f.holdBranch=true;break;
                case 5:f.late=true;break;
                case 6:f.peer=true;break;
                case 7:f.words[0x68/4]=0;break;
                case 8:f.words[0x40/4]=4096;break;
                case 9:f.words[0xe1c/4]=1;break;
                case 10:f.words[0xe18/4]=1;break;
                case 11:f.words[0x258/4]=1;break;
                case 12:f.words[0x804/4]=1;break;
                case 13:f.words[(f.port.hub()?0x614:0x64)/4]=1;break;
            }
            auto b=execute(f,n);
            assert(!b.ok() && !f.changed && bool(f.nonce)==b.retained);
            if (i<4) assert(!b.changed);
        }
        printf("request %u: %u live checks, %u reads, %u writes faulted individually\n",n,m.step,m.reads,m.writes);
    }
    constexpr unsigned absent[]={0x64,0xe24,0xe28};
    for (unsigned n=1;n<=count;++n) for (unsigned bad:absent) {
        Model f(n);
        f.words[bad/4]=UINT32_MAX;
        const auto b=execute(f,n);
        assert(b.ok()==f.port.hub() && b.retained==!b.ok());
        if (!f.port.hub() && bad!=0x64) {
            Model noDepth(n); noDepth.words[bad/4]=0;
            const auto c=execute(noDepth,n);
            assert(!c.ok() && !c.retained && c.error==R::Unsupported);
        }
    }
    Model fractional(loop);
    fractional.root=0x2601;
    assert(execute(fractional,loop).ok());
    // d0eb069 reported 0x100000 on SE6 and Hub 3/4. Exercise both
    // bypass encodings, the vote lifecycle and late loss of gating.
    for (unsigned n=1;n<=loop;++n) {
        for (unsigned cfg=0x100000;cfg<=0x100001;++cfg) {
            Model automatic(n); automatic.root=cfg;
            const auto a=execute(automatic,n);
            assert(a.cfg==cfg && a.hz==19200000 && !automatic.nonce && !automatic.changed);
            if (n==loop) {
                assert(!a.ok() && a.error==R::HardwareControl && !automatic.connected && !a.writes);
                continue;
            }
            assert(a.ok() && a.writes==4 && automatic.connected && !automatic.local && !a.echoed);
            assert(automatic.gccVotes==0x80000000 && automatic.off && automatic.reads);
            for (unsigned i=2;i<=automatic.cfgReads;++i) {
                Model f(n); f.root=cfg; f.flipAt=i;
                const auto b=execute(f,n);
                assert(!b.ok() && !f.changed && bool(f.nonce)==b.retained);
                if (i==2) assert(!b.changed && !f.connected && !b.retained);
            }
        }
        for (unsigned fault=0;fault<7;++fault) {
            Model f(n); f.root=0x100000;
            auto error=R::Config;
            switch (fault) {
                case 0: f.root=0x102601; break;
                case 1: f.root=0x100100; break;
                case 2: f.root=UINT32_MAX; error=R::RootRead; break;
                case 3: f.cmd=1; error=R::RootUpdate; break;
                case 4: if (f.port.hub()) continue; f.dfs=1; error=R::RootDfs; break;
                case 5: if (n==loop) continue; f.gccVotes|=f.port.bit; error=R::Conflict; break;
                case 6: if (n==loop) continue; f.cmd=1u<<31; error=R::Halt; break;
            }
            const auto b=execute(f,n);
            assert(!b.ok() && b.error==error && !f.connected && !f.reads && !f.changed);
            if (fault==6) assert(b.retained && b.writes==2);
            else assert(!b.retained && !b.writes);
        }
    }
    for (unsigned i=0;i<7;++i) {
        Model f(loop);
        switch (i) {
           case 0:f.badRx=true;break;
           case 1:f.rxTooLong=true;break;
           case 2:f.missing=true;break;
           case 3:f.stuck=true;break;
           case 4:f.stalled=true;break;
           case 5:f.uncancelled=true;break;
           case 6:f.missing=true;f.clockStalled=true;break;
        }
        auto r=execute(f,loop);
        assert(!r.ok() && r.retained==(i==1 || i==3 || i==5));
        assert(r.retained==bool(f.nonce));
    }
    Model m(1);
    assert(!execute(m,0).ok() && !execute(m,loop+1).ok() && !m.prepared);
}
#include "nx729j_qup_devices.h"
int main() { checks(); devices(); }
