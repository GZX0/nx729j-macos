// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include "../package/NxEusb2.h"

namespace {
using namespace nx_eusb2;
struct Bus {
    uint8_t reg[256]{};
    unsigned accesses=0, fail=0, revoke=0, checks=0, writes=0, ignored=0, polls=0, delays=0;
    unsigned readyAt=1, change=0;
    bool dead=false;
    explicit Bus(bool warm) {
        reg[4]=0xb; reg[5]=0xe;
        if(warm) {
            reg[0x46]=0x80; reg[0x51]=8; reg[0x54]=3; reg[0x57]=5;
        }
    }
    bool owns() {
        assert(!dead);
        if(++checks==revoke) dead=true;
        return !dead;
    }
    bool access() {
        assert(!dead);
        if(++accesses==fail) dead=true;
        return !dead;
    }
    Result configure(bool init, bool host) {
        return nx_eusb2::configure(init,host,[&](){return owns();},
            [&](uint8_t addr,uint8_t &v) {
                if(!access()) return false;
                if(addr==8 && ++polls==readyAt) reg[8]=128;
                v=reg[addr];
                if(accesses==change) v^=1;
                return true;
            },[&](uint8_t addr,uint8_t v) {
                if(!access()) return false;
                assert(addr==0x46 || addr==0x51 || addr==0x54 || addr==0x57 ||
                       addr==0xe8 || addr==0xed);
                if(addr==0xe8 || addr==0xed) assert(polls && (reg[8]&128));
                if(++writes!=ignored) reg[addr]=v;
                return true;
            },[&](unsigned us){assert(us==10); ++delays;});
    }
};
}

int main() {
    Bus cold(false);
    assert(cold.configure(true,true)==Ready && cold.writes==6);
    assert(cold.reg[0x51]==10 && cold.reg[0x54]==3 && cold.reg[0x57]==4);
    assert(cold.reg[0xe8]==64 && cold.reg[0xed]==64);
    for(unsigned i=1;i<=cold.accesses;++i) {
        Bus failed(false); failed.fail=i;
        assert(failed.configure(true,true)==Access && failed.accesses==i && failed.dead);
    }
    for(unsigned i=1;i<=cold.checks;++i) {
        Bus revoked(false); revoked.revoke=i;
        assert(revoked.configure(true,true)==Access && revoked.checks==i && revoked.dead);
    }
    for(unsigned i=1;i<=cold.writes;++i) {
        Bus lost(false); lost.ignored=i;
        assert(lost.configure(true,true)==Verify);
    }
    Bus warm(true);
    assert(warm.configure(true,false)==Ready && !warm.writes);
    for(unsigned i=0;i<100;++i) {
        assert(warm.configure(false,true)==Ready && warm.writes==4*i+2);
        assert(warm.configure(false,false)==Ready && warm.writes==4*i+4);
        assert(!warm.reg[0xe8] && !warm.reg[0xed] && warm.reg[0x51]==8 && warm.reg[0x57]==5);
    }
    Bus change(true);
    assert(change.configure(false,true)==Ready);
    for(unsigned i=change.accesses-4;i<=change.accesses;++i) {
        Bus bad(true);
        bad.change=i;
        if(i==change.accesses-1) continue; // only RPTR_OK is invariant
        assert(bad.configure(false,true)==Changed);
    }
    for(unsigned i=0;i<256;++i) {
        Bus b(true); b.reg[5]=uint8_t(i);
        if(i!=14) assert(b.configure(true,true)==Identity && !b.writes);
        Bus f(true); f.reg[0xed]=uint8_t(i);
        if(i!=0 && i!=64) assert(f.configure(true,true)==Configuration && !f.writes);
    }
    Bus unknown(true); unknown.reg[0x54]=1;
    assert(unknown.configure(true,true)==Configuration && !unknown.writes);
    Bus missing(false);
    assert(missing.configure(false,true)==Configuration && !missing.writes);
    Bus slow(true); slow.readyAt=51;
    assert(slow.configure(true,false)==Ready && slow.delays==50 && !slow.writes);
    Bus stalled(true); stalled.readyAt=52;
    assert(stalled.configure(true,true)==Timeout && stalled.delays==50 && !stalled.writes);
}
