// SPDX-License-Identifier: BSD-2-Clause-Patent
// Deterministic IOUSBHostFamily client for the DP0 + xHCI board fixture.
// Issue real downstream requests over the shared mailbox. Only the test
// owns this client, and it cannot see the board's DMA contents.
struct DockClient {
    unsigned step=0, keys=0, motion=0, during=0;
    uint64_t prior=0;
    uint64_t child[2]{};
    Work control{},in[2]{},bitmap{};
    bool send(uint64_t cookie,SetupPacket setup) {
        return nativeMail.post({cookie,0,setup.length,setup},control);
    }
    bool publish(const Route &r) {
        assert(!r.parent && !r.hub && r.slot>=1 && r.slot<=3);
        if (r.slot==1) assert(!r.port && r.speed==3);
        else {
            assert(r.port==r.slot-1 && r.appleSpeed()==r.port-1 && !child[r.port-1]);
            child[r.port-1]=r.cookie;
        }
        return nativeMail.publish(r);
    }
    void poll(uint64_t turn) {
        if (turn==prior) return;
        assert(turn==prior+1);
        prior=turn;
        Reply b{};
        if (control.ticket) {
            if (!nativeMail.pop(control,b)) return;
            assert(b.status==Result::Done);
            control={};
        }
        if (step==0) {
            assert(nativeMail.post({1,0x81,2,{}},bitmap) && send(1,{0x80,6,0x100,0,18}));
        } else if (step==1) {
            assert(b.bytes==18 && b.data[8]==0x42 && send(1,{0,9,3,0,0}));
        } else if (step==2) {
            assert(send(1,{0xa0,6,0x2900,0,9}));
        } else if (step<19) {
            const unsigned k=(step-3)/8;
            const auto port=uint16_t(k+1);
            const uint64_t cookie=child[k];
            switch ((step-3)%8) {
            case 0:
                if (!k) assert(b.bytes==9 && b.data[2]==2);
                else assert(b.bytes==63 && b.data[3]==6);
                assert(send(1,{0xa3,0,0,port,4}));break;
            case 1: assert(b.bytes==4 && b.data[2]==1 && send(1,{0x23,1,16,port,0}));break;
            case 2: assert(send(1,{0x23,3,4,port,0}));break;
            case 3: assert(send(1,{0xa3,0,0,port,4}));break;
            case 4: assert(b.bytes==4 && b.data[2]==16 && send(1,{0x23,1,20,port,0}));break;
            case 5: assert(cookie && send(cookie,{0x80,6,0x100,0,18}));break;
            case 6: assert(b.bytes==18 && b.data[8]==1 && send(cookie,{0,9,1,0,0}));break;
            case 7: assert(send(cookie,{0x81,6,0x2200,0,512}));break;
            }
        } else {
            if (step==19) assert(b.bytes>=32 && b.data[3]==2);
            for (unsigned k=0;k<2;++k) {
                if (in[k].ticket) {
                    if (!nativeMail.pop(in[k],b)) continue;
                    assert(b.status==Result::Done);
                    if (k) { assert(b.bytes==5 && b.data[0]==7); ++motion; }
                    else {assert(b.bytes==8 && b.data[2]>=4 && b.data[2]<=19); ++keys;}
                    if (beats && scanModel->fetching) ++during;
                }
                assert(nativeMail.post({child[k],0x81u+k,8,{}},in[k]));
            }
        }
        ++step;
    }
};
static DockClient client{};
