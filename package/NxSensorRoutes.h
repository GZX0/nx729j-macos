// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J ADSP FastRPC stream evidence. Consume values already read during
// the four pre-publication surveys. No MMIO callback, addresses, TTBRs,
// mapping operations or permission to allocate an Apps SMMU context here.
#pragma once
#include <stdint.h>

namespace nx_rpc {
struct Snapshot {
    // Per group i = 0..4, bits 3i..3i+2 correspond to the two members
    // of 0x1003+i/mask 0x80, then 0x1063+i (exact). DT cb10..14 are
    // client labels, not hardware bank numbers.
    unsigned active=0, inactive=0, bypass=0, fault=0, multiple=0;
    unsigned staged=0, wide=0, peer=0, sameBank=0;
    bool partial=false;
};

struct Capture {
    static constexpr unsigned slots=105, banks=70, rounds=4;
    struct Stream {
        uint32_t smr, s2cr;
        bool valid() const { return smr>>31; }
        unsigned mask() const { return (smr>>16)&0x7fff; }
        unsigned kind() const { return (s2cr>>16)&3; }
        unsigned bank() const { return s2cr&255; }
        bool matches(unsigned id) const { return !((smr^id)&0x7fffu&~mask()); }
        bool empty() const { return !smr && (!s2cr || s2cr==0x20000); }
        bool local(unsigned i) const {
            // A valid SMR is wholly inside this client's set only if
            // it selects one element or exactly the masked pair.
            return !mask() ? (matches(0x1003+i)||matches(0x1083+i)||matches(0x1063+i)) :
                   mask()==0x80 && matches(0x1003+i);
        }
    };
    Stream row[slots]{};
    bool enabled[banks]{};
    unsigned pass=0, next=0;
    bool changed=false;

    // Called only under the existing shared lock. A missing, repeated or
    // changed row invalidates this observation, never the original user.
    void route(unsigned i, uint32_t smr, uint32_t s2cr) {
        if (changed) return;
        if (pass>=rounds || i>=slots || i!=next || smr==UINT32_MAX || s2cr==UINT32_MAX) {
            changed=true; return;
        }
        const Stream r{smr,s2cr};
        if ((smr&0x8000u) || (r.valid() && (r.kind()==3 || (!r.kind() && r.bank()>=banks))) ||
            (pass && (smr!=row[i].smr || s2cr!=row[i].s2cr))) { changed=true; return; }
        if (!pass) row[i]=r;
        ++next;
    }
    void context(unsigned i, uint32_t control) {
        if (changed) return;
        if (pass>=rounds || i>=banks || next!=slots+i || control==UINT32_MAX ||
            (pass && enabled[i]!=bool(control&1))) { changed=true; return; }
        if (!pass) enabled[i]=control&1;
        if (++next==slots+banks) { ++pass; next=0; }
    }

    // Only the successful owner's release store publishes these values.
    // Analysis happens on the reader's thread, long after the lock is gone.
    bool describe(Snapshot &s) const {
        s={};
        if (pass!=rounds || next || changed) return false;
        for (const auto &r:row) if (!r.valid() && !r.empty()) s.partial=true;
        for (unsigned i=0;i<5;++i) {
            const unsigned targets[]={0x1003+i,0x1083+i,0x1063+i};
            unsigned chosen=banks;
            bool same=true;
            for (unsigned j=0;j<3;++j) {
                const unsigned bit=1u<<(3*i+j);
                const Stream *only=nullptr;
                for (const auto &r:row) {
                    if (r.empty() || !r.matches(targets[j])) continue;
                    if (!r.valid()) {
                        // Zero SMR with a staged S2CR has no known SID.
                        if (r.smr) s.staged|=bit;
                        continue;
                    }
                    if (!r.local(i)) s.wide|=bit;
                    if (only) s.multiple|=bit;
                    only=&r;
                }
                if (!only || (s.multiple&bit)) { same=false; continue; }
                if (only->kind()) {
                    if (only->kind()==1) s.bypass|=bit;
                    else s.fault|=bit;
                    same=false;
                    continue;
                }
                const unsigned bank=only->bank();
                if (enabled[bank]) s.active|=bit;
                else { s.inactive|=bit; same=false; }
                if (chosen==banks) chosen=bank;
                else if (chosen!=bank) same=false;
                for (const auto &r:row) {
                    if (r.empty() || r.kind() || r.bank()!=bank) continue;
                    if (!r.valid() || !r.local(i)) { s.peer|=bit; break; }
                }
            }
            // This is a topology observation, not evidence of current
            // ownership, valid translations, coherent DMA or usable IOVAs.
            if (same) s.sameBank|=1u<<i;
        }
        return true;
    }
};
} // namespace nx_rpc
