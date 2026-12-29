// SPDX-License-Identifier: BSD-2-Clause-Patent
// Use the production parser on a synthetic, in-memory cmd-db.
#include <assert.h>
#include <string.h>
#include "../package/NxAdspRequests.h"

using namespace nx_adsp;
using BW = Bandwidth;
static_assert(LinkCount == 8);

static Plan fixture(bool phone = false) {
    uint8_t db[144 + 32 * LinkCount]{};
    const auto put = [&](unsigned off, uint32_t value, unsigned bytes) {
        assert(off + bytes <= sizeof db);
        for (unsigned n = 0; n < bytes; ++n) db[off + n] = uint8_t(value >> (8 * n));
    };
    put(4, QCOM_CMD_DB_MAGIC, 4);
    put(8, nx_wcn::Bcm, 2);
    put(12, LinkCount * 24, 2);
    put(14, LinkCount, 2);
    const unsigned vcd[] = {9, 1, 4, 4, 1, 9, 4, 1};
    // bd4cf97 kern.nxbat_plan. Only the domain IDs and final votes
    // reproduce the phone. Addresses and scaling fields are synthetic.
    const unsigned board[] = {10, 1, 0, 12, 6, 3, 3, 1};
    for (unsigned i = 0; i < LinkCount; ++i) {
        const unsigned entry = 144 + i * 24, aux = 144 + LinkCount * 24 + i * 8;
        memcpy(db + entry, linkNames[i], strlen(linkNames[i]));
        put(entry + 16, 0x50000 + i * 4, 4);
        put(entry + 20, 8, 2);
        put(entry + 22, i * 8, 2);
        if (i != ACV && i != SH1) {
            put(aux, phone ? 1000 : 1000000000, 4);
            put(aux + 4, 1, 2);
        }
        put(aux + 6, phone ? board[i] : vcd[i], 1);
    }
    Plan p{};
    for (unsigned i = 0; i < LinkCount; ++i) {
        const int rc = p.inspectLink(db, sizeof db, i);
        if (phone && (i == LP0 || i == ACV)) {
            assert(rc == QcomRpmhCorrupt && p.check[i] == nx_wcn::BcmCheck::PreviewOnly);
        } else assert(!rc && p.check[i] == nx_wcn::BcmCheck::Ok);
        if (phone && i != ACV && i != SH1) assert(p.link[i].y == BW::maxVote);
    }
    if (!phone) assert(p.link[SH0].y == 268 && p.link[MC0].y == 1073 && p.link[CE0].y == 536);
    assert(p.link[ACV].y == 8 && p.link[SH1].y == 1);
    return p;
}

static void empty(const BW &b) {
    assert(!b.count && !b.domains && !b.maxGroup && !b.batches && !b.commitMask && !b.endMask);
    for (const auto &r : b.row) assert(!r.x && !r.y && !r.vcd && !r.link && !r.commit && !r.batch);
}

static void layouts(const Plan &p) {
    BW b;
    assert(!b.preview(p));
    assert(b.count == 8 && b.domains == 3 && b.maxGroup == 3 && b.batches == 3);
    assert(b.commitMask == 0xa4 && b.endMask == 0xa4);
    const unsigned order[] = {SH0, CE0, SH1, MC0, ACV, SN0, LP0, SN3};
    for (unsigned i = 0; i < LinkCount; ++i) {
        const auto &r = b.row[i];
        assert(r.link == order[i] && !r.x && r.y == unsigned(p.link[r.link].y) && r.batch == i/3);
    }
    assert(!b.preview(p, BW::Lpass));
    assert(b.count == 4 && b.batches == 1 && b.commitMask == 0xd && b.endMask == 8);
    assert(!b.preview(p, BW::Scm));
    assert(b.count == 7 && b.batches == 2 && b.commitMask == 0x64 && b.endMask == 0x44);
    assert(b.preview(p, BW::Both, 2) == BW::TooWide);
    empty(b);
    for (unsigned fault = 0; fault < 10; ++fault) {
        Plan q = p;
        if (fault == 0) q.link[CE0].vcd = -1;
        if (fault == 1) q.link[SH0].vcd = 256;
        if (fault == 2) q.link[LP0].y = 0;
        if (fault == 3) q.link[SN0].y = 0x4000;
        if (fault == 4) q.link[ACV].y = 1;
        if (fault == 5) q.link[SH1].y = 8;
        const unsigned clients = fault == 6 ? 0u : fault == 7 ? 4u : unsigned(BW::Both);
        const unsigned slots = fault == 8 ? 0 : fault == 9 ? 5 : 4;
        assert(b.preview(q, clients, slots) == BW::Invalid);
        empty(b);
        if (!fault) assert(!b.preview(q, BW::Lpass)); // unrelated SCM link
    }
}

static void sparseLabels(Plan p) {
    BW b;
    BW::Baseline baseline{};
    for (auto &load : baseline.link) load = {0, 0};
    // Mutating IDs alone cannot turn an Ok record into PreviewOnly.
    for (auto &link : p.link) link.vcd = link.vcd == 1 ? 10 : link.vcd == 4 ? 13 : 255;
    assert(!b.preview(p));
    assert(b.count == 8 && b.domains == 3 && b.maxGroup == 3 && b.batches == 3);
    assert(b.commitMask == 0xa4 && b.endMask == 0xa4);
    const unsigned order[] = {SH0, CE0, SH1, MC0, ACV, SN0, LP0, SN3};
    for (unsigned i = 0; i < LinkCount; ++i) {
        assert(b.row[i].link == order[i] && b.row[i].vcd == unsigned(p.link[order[i]].vcd));
    }
    assert(b.transition(p, BW::Both, 0, baseline) == BW::Invalid);
    empty(b);
    assert(b.transition(p, 0, BW::Both, baseline) == BW::Invalid);
    empty(b);
    assert(b.preview(p, BW::Both, 2) == BW::TooWide);
    empty(b);
    // Exercise every insertion point with eight distinct descending IDs.
    for (unsigned i = 0; i < LinkCount; ++i) p.link[i].vcd = 255 - int(i);
    assert(!b.preview(p));
    assert(b.domains == 8 && b.commitMask == 0xff && b.endMask == 0x88);
    for (unsigned i = 0; i < LinkCount; ++i) assert(b.row[i].link == LinkCount - 1 - i);
}

static void boardHandover() {
    using PC = ProxyChange;
    Plan p = fixture(true);
    p.xo = 3;
    p.maximum[0] = 7;
    p.maximum[1] = 4;
    constexpr PC::State off{0, false}, both{BW::Both, true}, retained{BW::Scm, false};
    PC::Peers other{};
    PC change;
    other.xo = 0; other.xoActiveOnly = 3; other.lcx = 3; other.lmx = 2;
    assert(change.transition(p, off, both, other) == BW::UnknownBaseline);
    empty(change.bandwidth);
    for (auto &load : other.traffic.link) load = {0, 0};
    other.traffic.link[LP0] = {5, 12};
    other.traffic.link[MC0] = {9, 21};
    assert(!change.transition(p, off, both, other));
    const auto &b = change.bandwidth;
    assert(change.changed == 6 && b.count == 8 && b.domains == 6 && b.batches == 3);
    assert(b.commitMask == 0xf5 && b.endMask == 0xc4);
    assert(!change.transition(p, both, retained, other));
    assert(change.after.xo == 3 && change.after.lcx == 3 && change.after.lmx == 2);
    assert(b.count == 4 && b.commitMask == 15 && b.endMask == 8);
    assert(b.row[0].link == MC0 && b.row[0].x == 9 && b.row[0].y == BW::maxVote);
    assert(b.row[2].link == LP0 && b.row[2].x == 5 && b.row[2].y == 12);
    assert(b.row[3].link == ACV && b.row[3].y == 8);
    assert(!change.transition(p, retained, off, other));
    assert(b.count == 7 && b.commitMask == 0x75 && b.endMask == 0x44);
    assert(b.row[0].link == MC0 && b.row[0].x == 9 && b.row[0].y == 21);
    assert(b.row[6].link == ACV && !b.row[6].y);
    for (unsigned i = 0; i < LinkCount; ++i) {
        Plan bad = p;
        bad.check[i] = nx_wcn::BcmCheck::Address;
        assert(change.transition(bad, off, both, other) == BW::Invalid);
        empty(b);
        assert(!change.changed);
        auto missing = other;
        missing.traffic.link[i] = {};
        assert(change.transition(p, both, off, missing) == BW::UnknownBaseline);
        empty(b);
    }
}

static void transitions(const Plan &p) {
    BW b;
    BW::Baseline baseline{};
    assert(!b.preview(p));
    assert(b.transition(p, BW::Both, 0, baseline) == BW::UnknownBaseline);
    empty(b);
    assert(b.transition(p, 0, BW::Both, baseline) == BW::UnknownBaseline);
    for (auto &load : baseline.link) load = {0, 0};
    // Paths indexed by client set: none, LPASS, SCM, both.
    constexpr unsigned links[] = {0, 0x0f, 0xfe, 0xff};
    for (unsigned from = 0; from <= BW::Both; ++from) {
        for (unsigned to = 0; to <= BW::Both; ++to) {
            assert(!b.transition(p, from, to, baseline));
            unsigned seen = 0;
            for (unsigned i = 0; i < b.count; ++i) {
                const auto &r = b.row[i];
                const unsigned bit = 1u << r.link;
                assert(!(seen & bit));
                seen |= bit;
                const bool needed = links[to] & bit;
                const bool floor = !needed && (r.link == SN0 || r.link == SH0 || r.link == MC0);
                assert(r.x == unsigned(floor));
                assert(r.y == (needed ? unsigned(p.link[r.link].y) : unsigned(floor)));
            }
            assert(seen == links[from ^ to]);
            if (from == to) empty(b);
        }
    }
    // Other clients can retain an average, a stronger peak, or a mask.
    baseline.link[SH0] = {40, 1024};
    baseline.link[MC0] = {33, 0};
    baseline.link[ACV] = {0, 8};
    baseline.link[SH1] = {0, 1};
    assert(!b.transition(p, 0, BW::Both, baseline));
    assert(b.row[0].x == 40 && b.row[0].y == 1024);
    assert(b.row[3].x == 33 && b.row[3].y == 1073);
    assert(!b.transition(p, BW::Both, 0, baseline));
    assert(b.row[0].x == 40 && b.row[0].y == 1024);
    assert(b.row[3].x == 33 && b.row[3].y == 0);
    assert(b.row[2].y == 1 && b.row[4].y == 8);
    baseline.link[CE0] = {};
    assert(!b.transition(p, BW::Lpass, 0, baseline));
    baseline.link[ACV] = {0, -1};
    assert(b.transition(p, BW::Lpass, 0, baseline) == BW::UnknownBaseline);
    empty(b);
    const BW::Load invalid[] = {{1, 8}, {0, 1}, {-2, 8}, {0, 0x4000}};
    for (auto load : invalid) {
        baseline.link[ACV] = load;
        assert(b.transition(p, BW::Lpass, 0, baseline) == BW::Invalid);
        empty(b);
    }
}

static void grouping(Plan p) {
    // Exhaust all assignments to four domains and all local payload sizes.
    for (unsigned bits = 0; bits < 65536; ++bits) {
        unsigned sizes[4]{}, largest = 0;
        for (unsigned i = 0; i < LinkCount; ++i) {
            const unsigned vcd = (bits >> (2*i)) & 3u;
            p.link[i].vcd = int(vcd);
            if (++sizes[vcd] > largest) largest = sizes[vcd];
        }
        for (unsigned slots = 1; slots <= 4; ++slots) {
            BW b;
            const int rc = b.preview(p, BW::Both, slots);
            if (slots < largest) {
                assert(rc == BW::TooWide);
                empty(b);
                continue;
            }
            assert(!rc && b.count == LinkCount && b.maxGroup == largest);
            unsigned seen = 0, commits = 0, batches = 0, used = 0;
            for (unsigned i = 0; i < b.count; ++i) {
                const auto &r = b.row[i];
                assert(r.link < LinkCount && r.vcd == unsigned(p.link[r.link].vcd));
                assert(!(seen & (1u << r.link)));
                seen |= 1u << r.link;
                if (i) {
                    const auto &prev = b.row[i - 1];
                    assert(prev.vcd < r.vcd || (prev.vcd == r.vcd && prev.link < r.link));
                }
                assert(r.batch == batches && ++used <= slots);
                const bool last = i + 1 == b.count;
                const bool commit = last || r.vcd != b.row[i + 1].vcd;
                const bool split = last || (commit && used + sizes[b.row[i + 1].vcd] > slots);
                assert(r.commit == commit && bool(b.commitMask & (1u << i)) == commit);
                assert(bool(b.endMask & (1u << i)) == split);
                commits += commit;
                if (split) { ++batches; used = 0; }
            }
            assert(seen == 0xff && commits == b.domains && batches == b.batches);
        }
    }
}

static void proxyChanges(Plan p) {
    using PC = ProxyChange;
    constexpr PC::State idle{0, false}, running{BW::Both, true}, handed{BW::Scm, false};
    p.xo = Plan::xoOn;
    p.maximum[0] = 5;
    p.maximum[1] = 6;
    PC change;
    PC::Peers other{};
    assert(change.transition(p, idle, running, other) == BW::UnknownBaseline);
    assert(change.transition(p, running, idle, other) == BW::UnknownBaseline);
    for (auto &load : other.traffic.link) load = {0, 0};
    for (int xo = 0; xo <= 3; xo += 3) for (int ao = 0; ao <= 3; ao += 3)
        for (int cx = 0; cx <= 5; ++cx) for (int mx = 0; mx <= 6; ++mx) {
            other.xo = xo; other.xoActiveOnly = ao; other.lcx = cx; other.lmx = mx;
            const auto mask = (xo || ao ? 0u : 1u) | (cx < 5 ? 2u : 0u) | (mx < 6 ? 4u : 0u);
            assert(!change.transition(p, idle, running, other));
            assert(change.changed == mask && change.after.xo == 3 && change.after.lcx == 5 && change.after.lmx == 6);
            assert(change.before.xo == (xo | ao) && change.before.lcx == cx && change.before.lmx == mx);
            assert(change.bandwidth.count == 8);
            assert(!change.transition(p, running, handed, other));
            assert(change.changed == mask && change.after.xo == (xo | ao));
            assert(change.after.lcx == cx && change.after.lmx == mx && change.bandwidth.count == 4);
            for (const auto &row : change.bandwidth.row) {
                if (row.link && row.link <= ACV) assert(row.y == unsigned(p.link[row.link].y));
            }
        }
    for (unsigned i = 0; i < 10; ++i) {
        PC::Peers bad = other;
        if (i == 0) bad.xo = -1;
        if (i == 1) bad.xoActiveOnly = -1;
        if (i == 2) bad.lcx = -1;
        if (i == 3) bad.lmx = -1;
        if (i == 4) bad.traffic.link[ACV] = {};
        if (i == 5) bad.xo = 2;
        if (i == 6) bad.xoActiveOnly = 4;
        if (i == 7) bad.lcx = 6;
        if (i == 8) bad.lmx = 7;
        if (i == 9) bad.lmx = -2;
        assert(!change.transition(p, idle, running, other));
        assert(change.transition(p, running, idle, bad) == (i < 5 ? BW::UnknownBaseline : BW::Invalid));
        assert(!change.changed && change.after.xo == -1 && change.after.lcx == -1 && change.after.lmx == -1);
        empty(change.bandwidth);
    }
    assert(change.transition(p, running, idle, other, 2) == BW::TooWide);
    assert(!change.changed && change.before.xo == -1 && change.after.xo == -1);
    empty(change.bandwidth);
    p.xo = -1;
    assert(change.transition(p, running, idle, other) == BW::Invalid);
    assert(!change.transition(p, handed, idle, other) && !change.changed && change.bandwidth.count == 7);
    p.xo = 3; p.maximum[1] = 16;
    assert(change.transition(p, idle, running, other) == BW::Invalid);
}

static void requests() {
    using R=Requests;
    using PC=ProxyChange;
    using P=R::Packet;
    constexpr PC::State idle{0,false}, run{BW::Both,true}, dsp{BW::Lpass,true}, scm{BW::Scm,false};
    Plan p=fixture(true);
    p.xo=3; p.maximum[0]=7; p.maximum[1]=4;
    for (unsigned i=0;i<3;++i) p.arcAddress[i]=0x30000+4*i;
    BW shape{};
    assert(!R::preview(p,BW::Both,shape) && shape.commitMask==0xf5 && shape.endMask==0xc4);
    PC::Peers other{};
    other.xo=0; other.xoActiveOnly=0; other.lcx=3; other.lmx=2;
    for (auto &v:other.traffic.link) v={0,0};
    other.traffic.link[MC0]={9,21};
    for (unsigned i=0;i<11;++i) {
        auto bad=p;
        if (i<3) bad.arcAddress[i]=p.arcAddress[(i+1)%3];
        else bad.linkAddress[i-3]=p.linkAddress[(i-3+1)%LinkCount];
        R op{};
        assert(op.prepare(bad,idle,run,other,4)==BW::Invalid && !op.size());
        if (i>=3) {
            assert(R::preview(bad,BW::Both,shape)==BW::Invalid);
            empty(shape);
        }
        auto missing=other;
        if (!i) missing.xoActiveOnly=-1;
        else if (i==1) missing.lcx=-1;
        else if (i==2) missing.lmx=-1;
        else missing.traffic.link[i-3]={};
        assert(op.prepare(p,run,idle,missing,4)==BW::UnknownBaseline && !op.size());
    }
    R wrong{};
    assert(wrong.prepare(p,dsp,scm,other,4)==BW::Invalid); // no make-and-break shortcut
    assert(wrong.prepare(p,idle,run,other,1)==BW::TooWide);
    assert(wrong.prepare(p,idle,run,other,0)==BW::Invalid);
    assert(wrong.prepare(p,idle,run,other,5)==BW::Invalid);
    // Observed NX729J groups. Artificial addresses and known AP floors.
    constexpr unsigned order[]={MC0,SH0,SH1,SN3,SN0,CE0,LP0,ACV};
    constexpr uint32_t old[]={0x60024015,0x20004001,0x40000000,0,0x60004001,
                              0x40000000,0x40000000,0x40000000};
    constexpr uint32_t high[]={0x60027fff,0x20003fff,0x60000001,0x20003fff,0x60003fff,
                               0x60003fff,0x60003fff,0x60000008};
    P sent[6]{};
    for (unsigned direction=0;direction<2;++direction) {
        R op{};
        assert(!op.prepare(p,direction?run:idle,direction?idle:run,other,4) && op.size()==6);
        unsigned n=0, row=0;
        auto submit=[&](const P &packet,bool undo) {
            assert(!undo && packet.count && packet.count<=4 && op.outcome()==R::Applying);
            if (!direction) sent[n]=packet;
            if ((n<3)==!direction) {
                const unsigned sizes[]={3,4,1}, replies[]={5,14,1};
                assert(packet.count==sizes[n%3] && packet.replies==replies[n%3]);
                for (unsigned i=0;i<packet.count;++i,++row) {
                    const auto &c=packet.command[i];
                    assert(c.address==p.linkAddress[order[row]] &&
                           c.value==(direction?old[row]:high[row]) &&
                           c.old==(direction?high[row]:old[row]));
                    assert(c.message()==(packet.replies&(1u<<i)?0x10108u:0x10008u));
                }
            } else {
                constexpr unsigned begin[]={1,2,0}, end[]={0,1,2}, prior[]={0,3,2}, active[]={3,7,4};
                const auto &c=packet.command[0];
                const unsigned id=direction?end[n%3]:begin[n%3];
                assert(packet.count==1 && packet.replies==1 && c.address==p.arcAddress[id] &&
                       c.value==(direction?prior[id]:active[id]) && c.old==(direction?active[id]:prior[id]));
            }
            ++n;
            return R::Completed;
        };
        assert(op.apply([]{return true;},submit)==R::Applied && n==6 && row==8);
        assert(op.apply([]{return true;},submit)==R::Applied && n==6);
        assert(op.prepare(p,run,idle,other,4)==BW::Invalid);
    }
    for (unsigned fault=0;fault<6;++fault) {
        for (unsigned mode=0;mode<4;++mode) {
            R op{};
            assert(!op.prepare(p,idle,run,other,4));
            unsigned sends=0, undos=0;
            bool lease=true;
            auto submit=[&](const P &packet,bool undo) {
                if (!undo) {
                    if (sends++!=fault) return R::Completed;
                    if (mode==2) lease=false;
                    return mode==1?R::Uncertain:mode==2?R::Completed:R::NotQueued;
                }
                assert(undos<fault);
                const P &source=sent[fault-1-undos++];
                assert(packet.count==source.count && packet.replies==source.replies);
                for (unsigned i=0;i<packet.count;++i) {
                    const auto &c=packet.command[i],&s=source.command[i];
                    assert(c.address==s.address && c.message()==s.message() && c.old==s.value && c.value==s.old);
                }
                return mode==3?R::Uncertain:R::Completed;
            };
            const auto outcome=op.apply([&]{return lease;},submit);
            assert(sends==fault+1);
            if (mode==1 || mode==2) assert(outcome==R::Retain && !undos);
            else if (!fault) assert(outcome==R::Unchanged && !undos);
            else if (mode==3) assert(outcome==R::Retain && undos==1);
            else assert(outcome==R::RolledBack && undos==fault);
            assert(op.apply([]{return true;},submit)==outcome && sends==fault+1);
        }
    }
    other.xoActiveOnly=3; other.lcx=7; other.lmx=4;
    R held{};
    assert(!held.prepare(p,idle,run,other,4) && held.size()==3);
    assert(held.apply([]{return false;},[](const P &,bool){ assert(false); return R::Completed; })==R::Unchanged);
}

int main() {
    requests();
    const auto p = fixture();
    layouts(p);
    sparseLabels(p);
    boardHandover();
    transitions(p);
    proxyChanges(p);
    grouping(p);
}
