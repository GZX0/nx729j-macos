// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the production sysctl, read-only mapping and cmd-db parser. No
// WLAN, boot args, ADSP launch, firmware I/O or register writes are linked.
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "NxWcnRails.h"
#include "NxAdspPlan.h"
#include "NxAdspBandwidth.h"
#include "NxAdspRequests.h"
#include "NxIoPlan.h"

using IOOptionBits = unsigned;
constexpr IOOptionBits kIOMapInhibitCache = 1, kIOMapReadOnly = 2;
constexpr uint64_t kCmdDb = 0x81c60000, kCmdDbSize = 0x20000;
static uint8_t db[kCmdDbSize], copy[kCmdDbSize];
static unsigned allocs, frees, maps, releases, reads;
static bool failAlloc, failMap;
struct Window { bool mapped; };
extern "C" int nx_battery_db_text(char *, size_t);
static void *IOMallocData(size_t bytes) {
    assert(bytes == kCmdDbSize && allocs == frees);
    if (failAlloc) return nullptr;
    ++allocs;
    return copy;
}
static void IOFreeData(void *p, size_t bytes) {
    assert(p == copy && bytes == kCmdDbSize && allocs == frees + 1);
    memset(copy, 0, bytes);
    ++frees;
}
static bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits options) {
    assert(base == kCmdDb && size == kCmdDbSize && options == (kIOMapInhibitCache | kIOMapReadOnly));
    char busy[192];
    assert(nx_battery_db_text(busy, sizeof busy) == -EBUSY);
    ++maps;
    return w.mapped = !failMap;
}
static void unmap(Window &w) { assert(w.mapped); w.mapped = false; ++releases; }
static uint32_t rd(const Window &w, uint64_t at) {
    assert(w.mapped && at == 4 * reads && at <= kCmdDbSize - 4);
    uint32_t word;
    memcpy(&word, db + at, 4);
    ++reads;
    return word;
}
#include "NxInventory.inc"

struct Request { const void *newptr; char text[384]; };
static int capture(Request *req, const char *text, size_t size) {
    assert(!req->newptr && size <= sizeof req->text && size == strlen(text) + 1);
    memcpy(req->text, text, size);
    return 0;
}
static int (*provider)(char *, size_t);
static int (*planProvider)(char *, size_t);
static int (*bwProvider)(char *, size_t);
static int (*ioProvider)(char *, size_t);
#define nx_io_plan_text ioProvider
#define nx_battery_bw_text bwProvider
#define nx_battery_db_text provider
#define nx_battery_plan_text planProvider
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, Request *req)
#define SYSCTL_OUT capture
#define BDE_DC
enum { CTLTYPE_STRING = 1, CTLFLAG_RD = 2, CTLFLAG_LOCKED = 4 };
#define SYSCTL_PROC(parent, oid, key, flags, ptr, arg, fn, fmt, desc) \
    static int key(Request *r) { \
        assert((flags) == 7 && !strcmp(#parent, "_kern") && !strcmp(fmt, "A") && *desc); \
        return fn(nullptr, nullptr, 0, r); \
    }
#include "NxInventorySysctl.inc"
#undef nx_battery_db_text
#undef nx_battery_plan_text
#undef nx_battery_bw_text
#undef nx_io_plan_text

constexpr unsigned entry(unsigned i) { return 144 + 24 * i; }
constexpr unsigned aux(unsigned i) { return 144 + 256 + 8 * i; }
static void put16(unsigned at, uint16_t val) { memcpy(db + at, &val, 2); }
static void put32(unsigned at, uint32_t val) { memcpy(db + at, &val, 4); }
static void fixture() {
    memset(db, 0, sizeof db);
    put32(4, QCOM_CMD_DB_MAGIC);
    put16(8, 3); put16(12, 256); put16(14, 3);
    put16(24, 5); put16(26, 3 * 24); put16(28, 256); put16(30, 4);
    constexpr const char *names[] = {"xo.lvl", "lcx.lvl", "lmx.lvl", "LP0", "SH0", "MC0", "ACV"};
    for (unsigned i = 0; i < 7; ++i) {
        memcpy(db + entry(i), names[i], strlen(names[i]));
        put32(entry(i) + 16, (i < 3 ? 0x30000 : 0x50000) + i * 4);
        put16(entry(i) + 20, i ? 8 : 0); // XO has no ARC level list.
        put16(entry(i) + 22, i * 8);
        if (i < 3) put16(aux(i) + 2, 128);
        else if (i == 6) db[aux(i) + 6] = 1; // ACV fixture from ShengGmuVotesHostTests.c
        else { put32(aux(i), 1000); put16(aux(i) + 4, 16); } // zero high half of unit
    }
}
static void acvMetadata() {
    using Check = nx_wcn::BcmCheck;
    NxAdspInventory inv{};
    fixture();
    const unsigned vcd = aux(6) + 6;
    for (unsigned id = 0; id < 256; ++id) {
        db[vcd] = uint8_t(id);
        inv.inspect(db);
        assert(inv.result[6] == (id < 10 ? QcomRpmhOk : QcomRpmhCorrupt));
        assert(inv.admissionError() == (id < 10 ? 0 : -EINVAL));
        assert(inv.plan.link[nx_adsp::ACV].y == 8 && inv.plan.link[nx_adsp::ACV].vcd == int(id));
        assert(inv.plan.check[nx_adsp::ACV] == (id < 10 ? Check::Ok : Check::PreviewOnly));
        nx_wcn::BcmData output{123, 456, 9};
        const int rc = nx_wcn::checkEntry(db, sizeof db, "ACV", nx_wcn::Bcm, &output);
        assert(rc == inv.result[6]);
        if (id >= 10) assert(output.unit == 123 && output.width == 456 && output.vcd == 9);
        else assert(!output.unit && !output.width && output.vcd == id);
    }
    fixture();
    put32(aux(6), 1000); put16(aux(6) + 4, 16);
    inv.inspect(db);
    assert(!inv.admissionError()); // a populated scale is also legal
    for (unsigned fault = 0; fault < 10; ++fault) {
        fixture();
        db[vcd] = 13; // Even preview must still reject every independent error.
        if (fault == 0) put16(entry(6) + 20, 0);
        if (fault == 1) put16(entry(6) + 20, 7);
        if (fault == 2) put16(entry(6) + 20, 9);
        if (fault == 3) db[vcd + 1] = 1; // unknown layout
        if (fault == 4) put32(entry(6) + 16, 0x5001a);
        if (fault == 5) put32(entry(6) + 16, 0x40018);
        if (fault == 6) put32(entry(6) + 16, 0);
        if (fault == 7) {
            // Move the entire BCM table. Only the ACV offset points past the reservation.
            memcpy(db + 144 + 0xffff, db + aux(0), 7 * 8);
            put16(28, 0xffff); put16(entry(6) + 22, 0xffff);
        }
        if (fault >= 8) {
            put16(30, 5);
            memcpy(db + entry(7), db + entry(6), 24);
            if (fault == 8) memcpy(db + entry(7), "ALIAS", 5); // same address
            else put32(entry(7) + 16, 0x50020); // same name
        }
        inv.inspect(db);
        assert(inv.result[6] == QcomRpmhCorrupt && inv.admissionError() == -EINVAL);
        const Check why = fault < 3 ? Check::Length : fault == 3 ? Check::Reserved :
                          (fault == 4 || fault == 5 || fault == 8) ? Check::Address : Check::Record;
        assert(inv.plan.check[nx_adsp::ACV] == why);
        assert(inv.plan.link[nx_adsp::ACV].y == -2 && inv.plan.link[nx_adsp::ACV].vcd == -1);
        for (unsigned i = 0; i < 6; ++i) assert(!inv.result[i]);
    }
    fixture();
    db[entry(6) + 3] = 'X';
    inv.inspect(db);
    assert(inv.result[6] == QcomRpmhMissing && inv.admissionError() == -ENOENT);
    assert(inv.plan.check[nx_adsp::ACV] == Check::Missing);
    assert(nx_wcn::checkEntry(db, sizeof db, "ACVX", nx_wcn::Bcm) == QcomRpmhCorrupt);
    memcpy(db + entry(6), "SN7", 4);
    assert(nx_wcn::checkEntry(db, sizeof db, "SN7", nx_wcn::Bcm) == QcomRpmhCorrupt);
    fixture();
    assert(nx_wcn::checkEntry(db, aux(6) + 7, "ACV", nx_wcn::Bcm) == QcomRpmhCorrupt);
    for (unsigned i = 3; i < 6; ++i) memset(db + aux(i), 0, 6);
    inv.inspect(db);
    for (unsigned i = 3; i < 6; ++i) {
        assert(inv.result[i] == QcomRpmhCorrupt && inv.plan.check[i - 3] == Check::Scale);
    }
    assert(!inv.result[6] && inv.admissionError() == -EINVAL);
}
static void plans() {
    using namespace nx_adsp;
    // Exercise both divisions, no average channel multiplier, no wrap,
    // exact mask resources and the 14-bit cap.
    assert(peakY(LP0, {1000, 16, 0}, 0) == 0);
    assert(peakY(SH0, {1000, 1, 0}, 95) == 5);
    assert(peakY(CE0, {1000, 1, 0}, 95) == 11);
    assert(peakY(MC0, {1000, 1, 0}, 95) == 23);
    assert(peakY(SN0, {UINT32_MAX, 1, 0}, 1) == 1);
    assert(peakY(SN3, {UINT32_MAX, 1, 0}, UINT32_MAX) == 62);
    assert(peakY(MC0, {1, 65535, 0}, UINT32_MAX) == 16383);
    assert(peakY(ACV, {}, UINT32_MAX) == 8 && peakY(SH1, {}, UINT32_MAX) == 1);
    assert(peakY(ACV, {}, 0) == 0 && peakY(SH1, {}, 0) == 0);
    NxAdspInventory inv{};
    fixture();
    // Move the data past the 11-entry table before adding the SCM initiator.
    memmove(db + aux(0) + 64, db + aux(0), 7 * 8);
    put16(12, 320); put16(28, 320); put16(30, 8);
    for (unsigned i = 7; i <= 10; ++i) {
        const unsigned at = aux(i) + 64;
        memcpy(db + entry(i), linkNames[i - 3], 3);
        put32(entry(i) + 16, 0x50000 + i * 4);
        put16(entry(i) + 20, 8); put16(entry(i) + 22, i * 8);
        if (i != 10) { put32(at, UINT32_MAX); put16(at + 4, 1); }
        db[at + 6] = uint8_t(i - 1);
    }
    put16(aux(1) + 64 + 4, 0x180); put16(aux(1) + 64 + 6, 0x200);
    inv.inspect(db);
    const Plan &p = inv.plan;
    assert(p.xo == 3 && p.vendor[0] == 2 && p.maximum[0] == 3);
    assert(p.vendor[1] == -1 && p.maximum[1] == 1); // ARC clamping cannot satisfy 0x180
    assert(p.link[CE0].y == 124 && p.link[SN3].y == 62 && p.link[SN0].y == 62);
    assert(p.link[SH1].y == 1 && p.link[SH1].vcd == 9);
    db[aux(10) + 64 + 6] = 10;
    put32(entry(8) + 16, 0x50024); // SN3 aliases SN0
    put16(entry(7) + 20, 9); // unknown CE0 layout
    inv.inspect(db);
    for (unsigned i = CE0; i <= SN0; ++i) assert(p.link[i].y == -2 && p.link[i].vcd == -1);
    assert(p.link[SH1].y == 1 && p.link[SH1].vcd == 10 && p.check[SH1] == nx_wcn::BcmCheck::PreviewOnly);
    assert(!inv.admissionError()); // SCM observation is independent
    db[aux(3) + 64 + 7] = 1;
    put32(entry(8) + 16, 0x50010); // alias on SH0
    put32(entry(1) + 16, 0x30000);
    inv.inspect(db);
    assert(p.link[LP0].y == -2 && p.link[SH0].y == -2 && inv.admissionError() == -EINVAL);
    assert(p.xo == -1 && p.vendor[0] == -1 && p.maximum[0] == -1);
}
static void phoneDatabase() {
    using namespace nx_adsp;
    fixture();
    memmove(db + aux(0) + 64, db + aux(0), 7 * 8);
    put16(12, 320); put16(28, 320); put16(30, 8);
    constexpr uint8_t labels[LinkCount] = {10,1,0,12,6,3,3,1};
    for (unsigned i = 0; i < LinkCount; ++i) {
        const unsigned slot = 3+i, at = aux(slot)+64;
        memcpy(db+entry(slot),linkNames[i],strlen(linkNames[i]));
        put32(entry(slot)+16,0x50000+4*slot);
        put16(entry(slot)+20,8); put16(entry(slot)+22,slot*8);
        if (i!=ACV && i!=SH1) {put32(at,1000); put16(at+4,16);}
        db[at+6]=labels[i];
    }
}
static void phoneDomains() {
    using namespace nx_adsp;
    NxAdspInventory inv{};
    phoneDatabase();
    inv.inspect(db);
    assert(!inv.admissionError() && inv.plan.boardDomains());
    for (auto code:inv.plan.check) assert(code==nx_wcn::BcmCheck::Ok);
    Bandwidth bw{};
    assert(!Requests::preview(inv.plan,Bandwidth::Both,bw));
    assert(bw.count==8 && bw.domains==6 && bw.batches==3 && bw.commitMask==0xf5 && bw.endMask==0xc4);
    Bandwidth::Baseline peers{};
    assert(bw.transition(inv.plan,0,Bandwidth::Both,peers)==Bandwidth::UnknownBaseline);
    for (auto &load:peers.link) load={0,0};
    assert(!bw.transition(inv.plan,0,Bandwidth::Both,peers));
    // No stale acceptance when the next copy changes one field.
    for (unsigned i=0;i<LinkCount;++i) {
        const unsigned slot=3+i, at=aux(slot)+64;
        for (unsigned label=0; label<=255; ++label) {
            const auto saved=db[at+6];
            if (saved==label) continue;
            db[at+6]=uint8_t(label);
            inv.inspect(db);
            assert(inv.admissionError()==-EINVAL);
            db[at+6]=saved;
        }
        for (unsigned fault=0; fault<5; ++fault) {
            phoneDatabase();
            if (fault==0) db[at+7]=1;
            if (fault==1) put16(entry(slot)+20,7);
            if (fault==2) put32(entry(slot)+16,0x50000+4*(3+(i+1)%LinkCount));
            if (fault==3) put32(entry(slot)+16,0x40000+4*slot);
            if (fault==4) db[entry(slot)]='z';
            inv.inspect(db);
            assert(inv.admissionError());
        }
        phoneDatabase();
        inv.inspect(db);
        assert(!inv.admissionError());
    }
}
static void boardIo() {
    using namespace nx_io;
    constexpr unsigned base=144+1024;
    memset(db,0,sizeof db);
    put32(4,QCOM_CMD_DB_MAGIC);
    // Six VRMs + three ARC rails + XO + seven BCM entries.
    constexpr unsigned starts[]={0,6,10,17};
    constexpr unsigned kinds[]={4,3,5};
    constexpr const char *arcs[]={"xo.lvl","mx.lvl","cx.lvl","mmcx.lvl"};
    for(unsigned i=0;i<3;++i) {
        const unsigned s=8+16*i;
        put16(s,uint16_t(kinds[i])); put16(s+2,uint16_t(24*starts[i]));
        put16(s+4,1024); put16(s+6,uint16_t(starts[i+1]-starts[i]));
        for(unsigned j=starts[i];j<starts[i+1];++j) {
            const char *key=i==0?rails[j]:i==1?arcs[j-6]:links[j-10];
            memcpy(db+entry(j),key,strlen(key));
            put32(entry(j)+16,(kinds[i]<<16)+j*16);
            put16(entry(j)+22,uint16_t(j*16));
            unsigned data=base+j*16;
            if (i==0) {put16(entry(j)+20,4);db[data]=1;}
            else if (j==6) continue;
            else if (i==1) {
                constexpr uint16_t levels[]={0,56,64,192,256,384};
                put16(entry(j)+20,sizeof levels);
                memcpy(db+data,levels,sizeof levels);
            } else {
                put16(entry(j)+20,8);
                if(!Plan::mask(j-10)) {put32(data,1000000);put16(data+4,16);}
                db[data+6]=uint8_t(j);
            }
        }
    }
    NxAdspInventory inv{};
    reads=0;
    assert(!nxAdspResources(inv,true) && reads==kCmdDbSize/4);
    const auto &p=inv.ports;
    assert(p.bcm==127 && p.vrm==63 && p.mx==5 && p.cx==4 && p.xo);
    Request req{};
    assert(!nxio_plan(&req));
    assert(!strcmp(req.text,"io=preview vrm=3f bcm=7f xo=1 mx=5 cx=4 mmcx=1/2/3/4 baseline=unknown applied=0 vrm_check=000000\n"
          "SN2@10=240/700,1000/2500 SN0@11=240/700,1000/2500 SH1@12=0/1,0/1 SH0@13=60/700,250/2500 "
          "MC0@14=240/2800,1000/10000 ACV@15=0/8,0/8 CN0@16=1/1,1/1"));
    assert(nx_io_plan_text(req.text,strlen(req.text))==-EOVERFLOW && !req.text[0]);
    Flow peers[Count]{};
    for (auto &f:peers) {
        assert(!p.active(Speed::High,peers).valid);
        f.known=true;
    }
    auto idle=p.active(Speed::Off,peers);
    assert(idle.valid && idle.row[CN0].x==1 && idle.row[CN0].y==1 &&
           !idle.row[SN2].x && !idle.row[ACV].y && idle.row[MC0].x==1 && idle.row[SN0].y==1);
    peers[MC0]={120000,1200000,true}; peers[ACV]=peers[MC0];
    auto active=p.active(Speed::High,peers);
    assert(active.valid && active.row[MC0].x==360 && active.row[MC0].y==4800);
    idle=p.active(Speed::Off,peers);
    assert(idle.row[MC0].x==120 && idle.row[MC0].y==4800 && idle.row[ACV].y==8);
    peers[MC0]={UINT32_MAX,UINT32_MAX,true};
    active=p.active(Speed::Super,peers);
    assert(active.row[MC0].x==16383 && active.row[MC0].y==16383);
    // Different names aliasing the same VRM include +4/+8.
    Plan check{};
    // L15B did not pass the e495789 inventory. Prove that each distinct
    // cause can be reported while the blocked bit stays blocked.
    constexpr unsigned key=2;
    for (unsigned cause=0;cause<=7;++cause) {
        if (cause==1) db[entry(key)]='X';
        if (cause==2) {put16(entry(key)+20,0xffff); put16(entry(key)+22,0xffff);}
        if (cause==3) put32(entry(key)+16,0x40024);
        if (cause==4) memcpy(db+entry(5),rails[key],6);
        if (cause==5) put32(entry(5)+16,0x40028);
        if (cause==6) put16(entry(key)+20,3);
        if (cause==7) db[base+16*key]=2;
        check.inspect(db,sizeof db);
        assert(unsigned(check.check[key])==cause && bool(check.vrm&(1u<<key))==!cause);
        if (cause==5) {
            assert(!strcmp(check.l15bFirst.label(),"ldob16") && check.l15bFirst.offset==8);
            reads=0;
            assert(!nxAdspResources(inv,true) && reads==kCmdDbSize/4);
            assert(!nxio_plan(&req) && strstr(req.text,"vrm_check=005003 l15b_first=ldob16@8\n"));
            const size_t at=size_t(strstr(req.text," l15b_first")-req.text);
            assert(nx_io_plan_text(req.text,at+10)==-EOVERFLOW && !req.text[0]);
            assert(reads==kCmdDbSize/4);
        } else {
            assert(!check.l15bFirst.name[0] && !check.l15bFirst.cross && !check.l15bFirst.offset);
        }
        assert((check.vrm&dpRails)==dpRails && check.bcm==127);
        if (cause && cause!=4 && cause!=5) assert(check.vrm==0x3b);
        memcpy(db+entry(key),rails[key],6);
        put16(entry(key)+20,4);
        put16(entry(key)+22,16*key);
        put32(entry(key)+16,0x40020);
        memcpy(db+entry(5),rails[5],6);
        put32(entry(5)+16,0x40050);
        db[base+16*key]=1;
    }
    // Exercise the full name field including missing padding. A rejected
    // rail cannot become usable because a peer is recognized or redacted.
    const char *keys[]={"smpg6","bobb1","ldob10","ldob0","LDOB10","ldob15x","abcd","ldob1\n","ldob1111"};
    for (unsigned n=0;n<sizeof keys/sizeof *keys;++n) {
        memset(db+entry(5),0,8);
        memcpy(db+entry(5),keys[n],strlen(keys[n]));
        for (unsigned delta=0;delta<16;++delta) {
            put32(entry(5)+16,0x40020+delta);
            check.inspect(db,sizeof db);
            assert(check.check[key]==RailCheck::Alias && !(check.vrm&(1u<<key)));
            assert(!strcmp(check.l15bFirst.label(),n<3?keys[n]:"other") && check.l15bFirst.offset==delta);
        }
    }
    const auto sameAddress=[&](const char *expected) {
        check.inspect(db,sizeof db);
        assert(check.check[key]==RailCheck::Alias && !(check.vrm&(1u<<key)));
        char line[80];
        assert(check.l15bFirst.describe(line,sizeof line,snprintf)==int(strlen(expected)));
        assert(!strcmp(line,expected));
    };
    // The clock allowlist is limited to SM8550. A zero offset or equal
    // metadata never grants access to the regulator.
    put32(entry(5)+16,0x40020);
    for (char n='0';n<='9';++n) {
        char clock[8]="clka1";
        clock[4]=n;
        memcpy(db+entry(5),clock,sizeof clock);
        check.inspect(db,sizeof db);
        bool known=n!='0' && n!='5' && n!='9';
        assert(!strcmp(check.l15bFirst.label(),known?clock:"other") && check.check[key]==RailCheck::Alias);
    }
    db[entry(5)+4]='1'; db[entry(5)+7]='x';
    sameAddress(" l15b_first=other@0 l15b_aux=4:1/4:1/equal");
    memcpy(db+entry(5),"private!",8);
    reads=0;
    assert(!nxAdspResources(inv,true) && !nxio_plan(&req));
    assert(strstr(req.text,"vrm_check=005001 l15b_first=other@0 l15b_aux=4:1/4:1/equal\n"));
    assert(!strstr(req.text,"private") && reads==kCmdDbSize/4);
    const size_t stop=size_t(strstr(req.text," l15b_aux")-req.text);
    assert(nx_io_plan_text(req.text,stop+10)==-EOVERFLOW && !req.text[0] && reads==kCmdDbSize/4);
    put16(entry(5)+22,16*key);
    sameAddress(" l15b_first=other@0 l15b_aux=4:1/4:1/shared");
    put16(entry(5)+22,16*5);
    db[base+16*5+3]=1;
    sameAddress(" l15b_first=other@0 l15b_aux=4:1/4:1/diff");
    db[base+16*5+3]=0;
    db[base+16*5]=0xae;
    sameAddress(" l15b_first=other@0 l15b_aux=4:1/4:e/diff");
    db[base+16*5]=1;
    put16(entry(5)+20,0);
    sameAddress(" l15b_first=other@0 l15b_aux=4:1/0:-/opaque");
    put16(entry(5)+20,9);
    sameAddress(" l15b_first=other@0 l15b_aux=4:1/9:1/diff");
    put16(entry(key)+20,9);
    sameAddress(" l15b_first=other@0 l15b_aux=9:1/9:1/opaque");
    put16(entry(key)+20,4);
    put16(entry(5)+20,0xffff); put16(entry(5)+22,0xffff);
    sameAddress(" l15b_first=other@0 l15b_aux=na");
    put16(entry(5)+20,4); put16(entry(5)+22,16*5);
    // Same table, peer before target. An ambiguous target suppresses
    // the comparison even though the first peer still blocks L15B.
    uint8_t before[24];
    memcpy(before,db+entry(1),sizeof before);
    memcpy(db+entry(1),db+entry(5),sizeof before);
    sameAddress(" l15b_first=other@0 l15b_aux=4:1/4:1/equal");
    memcpy(db+entry(5),db+entry(key),sizeof before);
    sameAddress(" l15b_first=other@0 l15b_aux=na");
    memcpy(db+entry(1),before,sizeof before);
    put16(entry(5)+22,16*5);
    memset(db+entry(5),0,8); memcpy(db+entry(5),rails[5],6);
    db[entry(5)+7]=1; put32(entry(5)+16,0x40024);
    check.inspect(db,sizeof db);
    assert(!strcmp(check.l15bFirst.label(),"other"));
    db[entry(5)+7]=0; put32(entry(5)+16,0x140024);
    check.inspect(db,sizeof db);
    assert(check.check[key]==RailCheck::Alias && !strcmp(check.l15bFirst.label(),"cross"));
    put32(entry(5)+16,0x40050);
    put32(entry(10)+16,0x4002c); // conflicting address from the BCM table
    reads=0;
    assert(!nxAdspResources(inv,true) && !nxio_plan(&req));
    assert(strstr(req.text,"vrm_check=005000 l15b_first=cross@c") && !strchr(req.text,'\n'));
    assert(nx_io_plan_text(req.text,strlen(req.text))==-EOVERFLOW && !req.text[0]);
    put32(entry(10)+16,0x500a0);
    reads=0;
    assert(!nxAdspResources(inv,true) && !nxio_plan(&req) && !strstr(req.text,"l15b_first"));
    put32(entry(5)+16,0x40004); check.inspect(db,sizeof db);
    assert((check.vrm&0x21)==0);
    put32(entry(5)+16,0x40050); db[base+5*16]=2; check.inspect(db,sizeof db);
    assert(check.vrm==31);
    put16(base+7*16+10,256); check.inspect(db,sizeof db);
    assert(check.mx==-1 && check.cx==4);
    put16(base+9*16+6,0); check.inspect(db,sizeof db);
    assert(check.mmcx[0]==-1);
    db[base+16*16+7]=1; check.inspect(db,sizeof db);
    assert(check.bcm==63 && !check.preview(Speed::Super).valid);
    db[base+16*16+7]=0;
    for (unsigned i=0;i<Count;++i) {
        put16(entry(10+i)+20,6); check.inspect(db,sizeof db);
        assert(check.bcm==(127u^(1u<<i)) && !check.preview(Speed::High).valid);
        put16(entry(10+i)+20,8);
    }
    check.inspect(db,144); assert(!check.bcm && !check.vrm && !check.xo && check.cx<0);
}

int main() {
    plans();
    acvMetadata();
    NxAdspInventory inv{};
    for (unsigned i = 0; i < 3; ++i) {
        fixture();
        // Alias with a different name, outside the ARC table.
        put16(30, 5);
        memcpy(db + entry(7), "other", 5);
        put32(entry(7) + 16, 0x30000 + i * 4);
        inv.inspect(db);
        assert(inv.result[i] == QcomRpmhCorrupt && inv.admissionError() == -EINVAL);
        if (!i) assert(inv.plan.xo == -1);
        else assert(inv.plan.maximum[i - 1] == -1);
    }
    for (unsigned i = 0; i < 7; ++i) {
        fixture();
        db[entry(i)] = 'z';
        inv.inspect(db);
        for (unsigned j = 0; j < 7; ++j)
            assert(inv.result[j] == (j == i ? QcomRpmhMissing : QcomRpmhOk));
    }
    fixture();
    put32(entry(0) + 16, 0x40000); // XO in wrong address family
    put16(aux(1) + 2, 0);          // no LCX on corner
    put16(aux(3) + 4, 0);          // LP0 width absent
    put16(entry(4) + 20, 4);       // SH0 aux truncated
    put32(entry(5) + 16, 0x50018); // MC0 aliases ACV
    inv.inspect(db);
    for (unsigned i = 0; i < 7; ++i) assert(!strcmp(inv.status(i), i == 2 ? "present" : "invalid"));
    fixture();
    memcpy(db + entry(7), db + entry(3), 24);
    put16(30, 5);
    inv.inspect(db);
    assert(inv.result[3] == QcomRpmhCorrupt);
    put32(4, 0);
    inv.inspect(db);
    for (int rc : inv.result) assert(rc == QcomRpmhNoDb);

    fixture();
    Request r{};
    assert(nxbat_db(&r) == ENOTSUP);
    assert(nxbat_plan(&r) == ENOTSUP);
    assert(nxbat_bw(&r) == ENOTSUP);
    assert(nxio_plan(&r) == ENOTSUP);
    ioProvider = nx_io_plan_text;
    bwProvider = nx_battery_bw_text;
    planProvider = nx_battery_plan_text;
    provider = nx_battery_db_text;
    r.newptr = &r;
    assert(nxbat_db(&r) == EPERM && !allocs);
    assert(nxbat_plan(&r) == EPERM && !allocs);
    assert(nxbat_bw(&r) == EPERM && !allocs);
    assert(nxio_plan(&r) == EPERM && !allocs);
    r.newptr = nullptr;
    failAlloc = true;
    assert(nxbat_db(&r) == ENOMEM && !maps);
    failAlloc = false;
    failMap = true;
    assert(nxbat_db(&r) == EIO && maps == 1 && frees == 1 && !reads);
    failMap = false;
    for (unsigned i = 0; i < 2; ++i) {
        assert(!nxbat_db(&r));
        assert(!strcmp(r.text, "cmd_db=inventory xo.lvl=present lcx.lvl=present lmx.lvl=present "
                       "LP0=present SH0=present MC0=present ACV=present power=unknown pdc6=unchecked"));
        assert(!nxbat_plan(&r));
        assert(!strcmp(r.text, "cmd_db=plan xo=3 lcx=-1/1 lmx=-1/1 applied=0 bcm=00001111\n"
                       "LP0=16383@0 SH0=16383@0 MC0=16383@0 ACV=8@1 CE0=-1@-1 SN3=-1@-1 SN0=-1@-1 SH1=-1@-1"));
        assert(!nxbat_bw(&r));
        assert(!strcmp(r.text, "bandwidth=preview slots=4 baseline=unknown applied=0\n"
                       "lpass rc=0 count=4 domains=2 batches=1 max=3 commit=0c end=08\n"
                       "scm rc=-1 count=0 domains=0 batches=0 max=0 commit=00 end=00\n"
                       "both rc=-1 count=0 domains=0 batches=0 max=0 commit=00 end=00"));
        assert(nx_battery_bw_text(r.text, strlen(r.text)) == -EOVERFLOW);
        assert(nx_battery_bw_text(nullptr, 0) == -EINVAL);
        assert(!nxio_plan(&r) && !strcmp(r.text,"io=preview vrm=00 bcm=38 xo=1 mx=-1 cx=-1 mmcx=-1/-1/-1/-1 baseline=unknown applied=0 vrm_check=111111"));
        assert(nx_io_plan_text(r.text,strlen(r.text))==-EOVERFLOW && !r.text[0]);
        assert(nx_io_plan_text(nullptr,0)==-EINVAL);
        assert(allocs == frees && frees == 2 && maps == 2 && reads == kCmdDbSize / 4 && releases == 1);
        memset(db, 0, sizeof db); // second call must use the cached result
    }
    // Refresh the simulated copy once. Only the preview accepts sparse
    // labels. All three sysctls reuse that copy without any more reads.
    fixture();
    db[aux(3) + 6] = 255;
    db[aux(6) + 6] = 13;
    reads = 0;
    assert(!nxAdspResources(inv, true) && inv.admissionError() == -EINVAL);
    assert(!nxbat_db(&r) && strstr(r.text, "LP0=invalid SH0=present MC0=present ACV=invalid"));
    assert(!nxbat_plan(&r) && strstr(r.text, "applied=0 bcm=70071111\nLP0=16383@255 SH0=16383@0 MC0=16383@0 ACV=8@13 "));
    assert(!nxbat_bw(&r) && strstr(r.text, "lpass rc=0 count=4 domains=3 batches=1 max=2 commit=0e end=08"));
    assert(allocs == frees && frees == 3 && maps == 3 && reads == kCmdDbSize / 4 && releases == 2);
    phoneDomains();
    boardIo();
}
