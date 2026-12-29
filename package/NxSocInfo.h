// SPDX-License-Identifier: BSD-2-Clause-Patent
// Global SMEM item 137, socinfo.ko on the NX729J A17 package. Read only
// the six routing words. Never copy the item, build string or serial.
#pragma once
#include <stdint.h>

namespace nx_soc {
constexpr uint32_t bytes=0x200000, toc=bytes-0x1000;
struct Identity {
    uint32_t format=0, soc=0, revision=0, platform=0, version=0, subtype=0;
    bool knownFormat() const { return format>=6 && format<=19; }
    bool mtp() const {
        return knownFormat() && (soc==519 || soc==536) &&
               (revision==0x10000 || revision==0x20000) &&
               platform==8 && version==0x10000 && !subtype;
    }
    bool same(const Identity &x) const {
        return format==x.format && soc==x.soc && revision==x.revision && platform==x.platform &&
               version==x.version && subtype==x.subtype;
    }
};

namespace detail {
struct Layout {
    uint32_t count=0, slot=0, base=0, span=0, line=0, lo=0, hi=0;
    uint32_t item=0, length=0, header=0, size=0, pads=0, entries=0;
    bool same(const Layout &x) const {
        return count==x.count && slot==x.slot && base==x.base && span==x.span && line==x.line &&
               lo==x.lo && hi==x.hi && item==x.item && length==x.length && header==x.header &&
               size==x.size && pads==x.pads && entries==x.entries;
    }
};

// The DSP or another processor may publish an allocation at any time.
// Inspect only validated offsets in this window. No allocator, doorbell
// or hardware mutex. A changing directory is never a route to a profile.
template<class Read> bool locate(Read &read, Layout &p) {
    uint32_t magic=0, version=0;
    constexpr uint32_t global=0xfffefffeu;
    if (!read(toc,magic) || magic!=0x434f5424 || !read(toc+4,version) || version!=1 ||
        !read(toc+8,p.count) || !p.count || p.count>(4096-32)/48) return false;
    for (uint32_t i=0; i<p.count; ++i) {
        const uint32_t e=toc+32+i*48;
        uint32_t hosts=0;
        if (!read(e+12,hosts)) return false;
        if (hosts!=global) continue;
        if (p.slot || !read(e,p.base) || !read(e+4,p.span) || !read(e+16,p.line) ||
            !p.base || (p.base&7) || p.base>=toc || p.span<120 || (p.span&7) ||
            p.span>toc-p.base || (p.line && (p.line<8 || p.line>4096 || (p.line&(p.line-1))))) return false;
        p.slot=e;
    }
    if (!p.slot) return false;
    for (uint32_t i=0; i<p.count; ++i) {
        const uint32_t e=toc+32+i*48;
        if (e==p.slot) continue;
        uint32_t start=0, size=0;
        if (!read(e,start) || !read(e+4,size) ||
            (size && start<p.base+p.span && uint64_t(start)+size>p.base)) return false;
    }
    uint32_t hosts=0, span=0;
    if (!read(p.base,magic) || magic!=0x54525024 || !read(p.base+4,hosts) || hosts!=global ||
        !read(p.base+8,span) || span!=p.span || !read(p.base+12,p.lo) || !read(p.base+16,p.hi) ||
        p.lo<32 || p.lo>p.hi || p.hi>span || ((p.lo|p.hi)&7)) return false;
    const uint32_t stride=p.line>16 ? p.line : 16;
    auto entry=[&](uint32_t at, bool cached, uint32_t &next) {
        if (++p.entries>1024) return false;
        uint32_t tag=0, size=0, pads=0;
        const uint32_t e=p.base+at;
        if (!read(e,tag) || (tag&65535)!=0xa5a5 || !read(e+4,size) || !read(e+8,pads) ||
            !size || (size&7) || (pads&65535)>=size) return false;
        const uint32_t prefix=pads>>16;
        uint32_t data;
        if (cached) {
            if (size>at-p.hi || prefix>stride-16u) return false;
            data=next=at-size;
        } else {
            if ((prefix&7) || prefix>p.lo-at-16 || size>p.lo-at-16-prefix) return false;
            data=at+16+prefix;
            next=data+size;
        }
        if ((tag>>16)==137) {
            if (p.item || size-(pads&65535)<0x44) return false;
            p.item=p.base+data; p.length=size-(pads&65535);
            p.header=e; p.size=size; p.pads=pads;
        }
        return true;
    };
    for (uint32_t at=32; at<p.lo; ) {
        if (p.lo-at<16 || !entry(at,false,at)) return false;
    }
    for (uint32_t end=span; end>p.hi; ) {
        if (end-p.hi<stride) return false;
        if (end-p.hi==stride) {
            // Linux bounds cached traversal by the next free header.
            if (end==span) return false;
            break;
        }
        if (!entry(end-stride,true,end)) return false;
    }
    return p.item!=0;
}

template<class Read> bool fields(Read &read, const Layout &p, Identity &id, bool reverse) {
    constexpr uint32_t offset[]={0,4,8,0x34,0x38,0x40};
    uint32_t *const target[]={&id.format,&id.soc,&id.revision,&id.platform,&id.version,&id.subtype};
    for (unsigned i=0; i<6; ++i) {
        const unsigned j=reverse ? 5-i : i;
        if (!read(p.item+offset[j],*target[j]) || (!j && !id.knownFormat())) return false;
    }
    return true;
}
} // namespace detail

template<class Read> bool observe(Read read, Identity &out) {
    out={};
    detail::Layout before{}, between{}, after{};
    Identity a{}, b{};
    if (!detail::locate(read,before) || !detail::fields(read,before,a,false) ||
        !detail::locate(read,between) || !before.same(between) ||
        !detail::fields(read,between,b,true) || !a.same(b) ||
        !detail::locate(read,after) || !between.same(after)) return false;
    out=a;
    return true;
}
} // namespace nx_soc
