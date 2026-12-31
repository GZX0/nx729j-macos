// SPDX-License-Identifier: MIT
// Compile inside a --offscreen scratch tree. Does not open any IOService.
// clang++ -std=c++17 -O2 -fobjc-arc -I/path/to/package presenter_check.mm \
//    -o presenter_check -framework Foundation -framework Metal
#import <Foundation/Foundation.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <vector>
#include "GpuScanoutClient.h"
#include "NxLandscape.h"

// The unmodified non-rotated paths refer to the bridge's two optional
// exports. There is no plugin in this test. Treat any call as a failure.
extern "C" const void *nmb_scanout_convert_air(size_t *) { std::abort(); }
extern "C" id native_bridge_metal_library_with_air(const void *,size_t) { std::abort(); }
extern "C" void NBWaitInFlight(uint64_t) {}
extern "C" void NBTraceSwap(uint64_t,uint64_t,uint64_t,uint32_t,uint32_t) {}

namespace {
using namespace gpupresent;
constexpr size_t w=2480,h=1116,ss=4992,ds=1120;
constexpr uint32_t guard=0xb3476c12u;
struct Submit {
    bool allow;
    unsigned calls=0;
    static bool take(void *ptr) {
        auto &s=*static_cast<Submit *>(ptr);
        return ++s.calls==1 && s.allow;
    }
};
// Bounded local transport to check the real staged client's wait / complete
// logic without connecting to any display, kernel or compositor object.
struct Fixture {
    NGPMode mode;
    NGPSwap frame;
    uint64_t dest;
    unsigned mapped=0, calls=0, rejected=0;
    bool timeout=false, expectingFailure=false;
    uint64_t length=0;
    static int exchange(void *ptr,uint32_t method,const void *in,size_t inSize,void *out,size_t outSize) {
        auto &t=*static_cast<Fixture *>(ptr);
        if (method==NGP_METHOD_MODE && !in && !inSize && out && outSize==sizeof t.mode) {
            std::memcpy(out,&t.mode,outSize);
            return 0;
        }
        if (method==NGP_METHOD_WAIT_SWAP && in && inSize==sizeof(NGPWait) && out && outSize==sizeof t.frame) {
            if (t.timeout) return (int)0xe00002d6u;
            ++t.frame.sequence;
            std::memcpy(out,&t.frame,outSize);
            return 0;
        }
        if (method==NGP_METHOD_COMPLETE_SWAP && in && inSize==sizeof(NGPComplete) && !out && !outSize) {
            const auto &record=*static_cast<const NGPComplete *>(in);
            if (record.sequence!=t.frame.sequence || record.reserved ||
                record.status!=(t.expectingFailure?0xe00002bcu:0u)) return 77;
            ++t.calls;
            if (record.status) ++t.rejected;
            return 0;
        }
        return 99;
    }
    static int map(void *ptr,uint64_t *address,uint64_t *size) {
        auto &t=*static_cast<Fixture *>(ptr);
        ++t.mapped;*address=t.dest;*size=t.length?t.length:t.mode.bytes;
        return 0;
    }
};
static bool client(id<MTLDevice> device,uint32_t *src,size_t srcBytes,uint32_t *dst,size_t dstBytes) {
    Fixture t{{NGP_VERSION,NGP_BGRX8888,h,w,4*ds,dstBytes},
              {0,(uintptr_t)src,srcBytes,2*ss,w,h,NGP_BGRX8888,0},(uintptr_t)dst};
    gpuscanout::Transport transport{&t,Fixture::exchange,Fixture::map,nullptr};
    gpuscanout::Stats stats{};
    gpuscanout::Client c;
    static_assert(!std::is_copy_constructible_v<gpuscanout::Client> &&
                  !std::is_copy_assignable_v<gpuscanout::Client>);
    if (c.serveOne(1) || c.open(nil,transport,&stats) || c.open(device,{},&stats) ||
        c.open(device,transport,nullptr) || t.mapped) return false;
    // An impossible mode must not reach the mapping callback.
    t.mode.stride=UINT64_MAX;
    if (c.open(device,transport,&stats) || t.mapped || stats.step!=2) return false;
    t.mode.stride=4*ds;
    ++t.dest;
    if (c.open(device,transport,&stats) || stats.step!=3 || c.serveOne(1)) return false;
    --t.dest;
    --t.mode.bytes;
    // A logical last row may fit and still lack the complete last page.
    if (c.open(device,transport,&stats) || stats.step!=3 || c.serveOne(1)) return false;
    t.length=dstBytes;
    if (!c.open(device,transport,&stats) || stats.step!=4 || t.mapped!=3) return false;
    if (c.open(device,transport,&stats) || t.mapped!=3) return false;
    t.timeout=true;
    if (!c.serveOne(1) || stats.timeouts!=1 || t.calls) return false;
    t.timeout=false;
    t.expectingFailure=true;
    t.frame.bytes=t.frame.stride*h-1;
    if (!c.serveOne(1) || stats.lastResult!=kBadFrame || t.calls!=1 || t.rejected!=1) return false;
    t.frame.bytes=UINT64_MAX;
    if (!c.serveOne(1) || stats.lastResult!=kBadFrame || t.calls!=2 || t.rejected!=2) return false;
    t.expectingFailure=false;
    t.frame.bytes=srcBytes;
    if (!c.serveOne(1) || stats.lastResult!=kOk || t.calls!=3 || stats.verified!=1 ||
        stats.mismatchRows || stats.frames!=1 || stats.failures!=2) return false;
    puts("client=fixture mode_rejected=1 map_rejected=2 reopen_rejected=1 timeout=1 rejected=2 completed=1 mismatch_rows=0");
    return true;
}
static int run(id<MTLDevice> device, uint32_t *source, size_t srcBytes,
               uint32_t *output, size_t dstBytes) {
    Presenter painter(device,{output,dstBytes,4*ds,h,w});
    if (!painter.ready()) return 3;
    const uint64_t began=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (!painter.prepareDesktop()) return 3;
    printf("prepare_ms=%.3f\n",(clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)-began)/1.e6);
    std::fill(output,output+dstBytes/4,guard);
    for (size_t i=0;i<srcBytes/4;++i) source[i]=uint32_t(i*2654435761u+(i>>8));
    // Reject wrong formats, overlapping, insufficient and unaligned sources
    // before the source import. Check every output word is still untouched.
    const Frame bad[]={
        {source,srcBytes,4*ss,w,h,0,255},
        {output,dstBytes,4*w,w,h,0,NGP_BGRX8888},
        {source,srcBytes,4*(w-1),w,h,0,NGP_BGRX8888},
        {source,srcBytes,4*(ss-1),w,h,0,NGP_RGBA16F_LINEAR},
        {source+1,srcBytes,4*ss,w,h,0,NGP_RGBA16F_LINEAR},
        {source,(size_t)getpagesize(),4*ss,w,h,0,NGP_RGBA16F_ENCODED},
    };
    for (const auto &f:bad) if (painter.present(f)!=kBadFrame) return 4;
    Submit stale{false};
    if (painter.rotateDesktop({source,srcBytes,2*ss,w,h,1,NGP_BGRX8888},Submit::take,&stale)!=kGpuFailed ||
        stale.calls!=1) return 4;
    if (!std::all_of(output,output+dstBytes/4,[](uint32_t x){return x==guard;})) return 5;
    puts("invalid=6 rejected=6 stale=1 untouched=1");
    const uint32_t rect[]={0,0,w,h};
    std::vector<uint32_t> reference(dstBytes/4,guard);
    uint8_t table[32768];
    // Same pages with a stable mapping key, interrupted by transient imports.
    // Revisit both LUTs to catch aliasing or accidental reuse of the last one.
    const uint32_t sequence[]={1,2,3,2,3,1};
    for (unsigned it=0;it<6;++it) @autoreleasepool {
        const auto fmt=sequence[it];
        const bool half=fmt!=NGP_BGRX8888;
        const size_t stride=half?ss:ss/2;
        for (unsigned k=0;k<32768;++k) table[k]=native_half::code(k,fmt==NGP_RGBA16F_ENCODED);
        const uint32_t id=it==0 || it==4 ? 0:1;
        const Frame frame{source,srcBytes,4*stride,w,h,id,fmt};
        source[it*256]=0x2c003800u+it*0x180u;
        std::fill(output,output+dstBytes/4,guard);
        if (!nxland::blit<w,h>(reference.data(),dstBytes,4*ds,source,srcBytes,4*stride,rect,rect,half,table))
            return 6;
        const uint64_t start=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        Submit lease{true};
        const auto result=painter.rotateDesktop(frame,Submit::take,&lease);
        if (lease.calls!=1) return 7;
        const double ms=(clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)-start)/1.e6;
        printf("frame=%u fmt=%u mapping=%u result=%d time_ms=%.3f\n",it,fmt,id,result,ms);
        if (result!=kOk || memcmp(output,reference.data(),dstBytes)) return 7;
    }
    puts("frames=6 mismatch=0 guard=ok import=cached+transient library=public-msl");
    return client(device,source,srcBytes,output,dstBytes)?0:10;
}
}
int main() {
    if (!getuid() || getuid()!=geteuid()) return 2;
    setvbuf(stdout,nullptr,_IOLBF,0);
    const size_t page=getpagesize();
    auto aligned=[page](size_t bytes){return (bytes+page-1)&~(page-1);};
    const size_t srcBytes=aligned(4*ss*h+64),dstBytes=aligned(4*ds*w+64);
    void *src=nullptr,*dst=nullptr;
    if (posix_memalign(&src,page,srcBytes) || posix_memalign(&dst,page,dstBytes)) {free(src);return 8;}
    int result=9;
    @autoreleasepool {
        id<MTLDevice> device=MTLCreateSystemDefaultDevice();
        if (device) result=run(device,(uint32_t *)src,srcBytes,(uint32_t *)dst,dstBytes);
    }
    free(src);free(dst);
    return result;
}
