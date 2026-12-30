// SPDX-License-Identifier: MIT
// NX729J offscreen check, using only new shared MTLBuffers and synthetic pixels.
// No CG display, IOSurface, compositor client, mapped scanout, or privileged API.
// clang++ -std=c++17 -O2 -fobjc-arc -I/path/to/GopFramebuffer -I.. metal_check.mm \
//     -o check -framework Foundation -framework Metal
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>
#include <unistd.h>
#include "NxLandscape.h"
#include "NativeHalfCodes.h"

static const char *source = R"metal(
#include <metal_stdlib>
using namespace metal;
kernel void nxmetal(device const uint *in [[buffer(0)]], device uint *out [[buffer(1)]],
                    device const uint *lut [[buffer(2)]], constant uint4 &p [[buffer(3)]],
                    constant uint &convert [[buffer(4)]], uint2 q [[thread_position_in_grid]]) {
    if (q.x>=p.y || q.y>=p.x) return;
    uint dst=q.y*p.w+q.x;
    uint row=(p.y-1u-q.x)*p.z;
    if (!convert) out[dst]=in[row+q.y];
    else {
        uint index=row+2u*q.y;
        uint rg=in[index],ba=in[index+1];
        out[dst]=0xff000000u|(lut[rg&65535u]<<16)|(lut[rg>>16]<<8)|lut[ba&65535u];
    }
}
// 16x8 threads fetch the source in runs of 8 adjacent pixels. Stage a
// transposed tile in workgroup memory and emit runs of 16 output pixels.
// Every lane reaches the barrier, including the last incomplete group.
kernel void nxgroup(device const uint *in [[buffer(0)]], device uint *out [[buffer(1)]],
                    device const uint *lut [[buffer(2)]], constant uint4 &p [[buffer(3)]],
                    constant uint &convert [[buffer(4)]], uint2 tid [[thread_position_in_threadgroup]],
                    uint2 group [[threadgroup_position_in_grid]]) {
    threadgroup uint tmp[16][9];
    uint col=2u*tid.y+(tid.x>>3),row=tid.x&7u;
    uint x=16u*group.x+col, y=8u*group.y+row;
    uint value=0;
    if (x<p.y && y<p.x) {
        uint base=(p.y-1u-x)*p.z;
        if (!convert) value=in[base+y];
        else {
            uint index=base+2u*y;
            uint rg=in[index],ba=in[index+1];
            value=0xff000000u|(lut[rg&65535u]<<16)|(lut[rg>>16]<<8)|lut[ba&65535u];
        }
    }
    tmp[col][row]=value;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    x=16u*group.x+tid.x; y=8u*group.y+tid.y;
    if (x<p.y && y<p.x) out[y*p.w+x]=tmp[tid.x][tid.y];
}
// At most 8 bits per entry. Compare 64 KiB of lookup data with the
// original 256 KiB allocation, keeping negative and NaN handling intact.
kernel void nxsmall(device const uint *in [[buffer(0)]], device uint *out [[buffer(1)]],
                    device const uchar *lut [[buffer(2)]], constant uint4 &p [[buffer(3)]],
                    constant uint &convert [[buffer(4)]], uint2 q [[thread_position_in_grid]]) {
    if (q.x>=p.y || q.y>=p.x) return;
    uint dst=q.y*p.w+q.x;
    uint row=(p.y-1u-q.x)*p.z;
    if (!convert) out[dst]=in[row+q.y];
    else {
        uint index=row+2u*q.y;
        uint rg=in[index],ba=in[index+1];
        out[dst]=0xff000000u|(uint(lut[rg&65535u])<<16)|(uint(lut[rg>>16])<<8)|uint(lut[ba&65535u]);
    }
}
)metal";

static uint64_t now() {
    return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
}

static bool trial(id<MTLDevice> device, id<MTLCommandQueue> queue,
                  id<MTLComputePipelineState> pipeline, bool smoke, unsigned format, bool compact) {
    const uint32_t w=smoke?17:2480,h=smoke?13:1116;
    const uint32_t convert=format!=0;
    const uint32_t srcPitch=w*(convert?2:1)+16, dstPitch=h+(smoke?19:20);
    const uint32_t p[]={w,h,srcPitch,dstPitch};
    const size_t srcWords=srcPitch*h+64,dstWords=dstPitch*w+64;
    const auto buf=[&](size_t n) {
        return [device newBufferWithLength:n*sizeof(uint32_t) options:MTLResourceStorageModeShared];
    };
    id<MTLBuffer> src=buf(srcWords),dst=buf(dstWords),lut=buf(compact?16384:65536);
    if (!src || !dst || !lut || !src.contents || !dst.contents || !lut.contents) return false;
    auto *in=(uint32_t *)src.contents,*out=(uint32_t *)dst.contents,*table=(uint32_t *)lut.contents;
    std::vector<uint8_t> cpuTable(32768);
    for (unsigned i=0;i<65536;++i) {
        const uint8_t code=native_half::code(uint16_t(i),format==2);
        if (compact) ((uint8_t *)table)[i]=code;
        else table[i]=code;
        if (i<32768) cpuTable[i]=code;
    }
    for (unsigned i=0;i<srcWords;++i) in[i]=0x9e3779b9u*i+0x082413u;
    constexpr uint32_t fill=0xa57f3cc3;
    std::vector<uint32_t> ref(dstWords,fill);
    const uint32_t rect[]={0,0,w,h};
    constexpr unsigned runs=5;
    double cpu[runs]{},gpu[runs]{};
    for (unsigned it=0;it<=(smoke?0:runs);++it) @autoreleasepool {
        // Each invocation sees a new frame. Include padding and a suffix sentinel.
        in[0]=0x28003c00u+0x01000100u*it;
        std::fill(out,out+dstWords,fill);
        const uint64_t c0=now();
        if (smoke) {
            for (unsigned y=0;y<w;++y)
                for (unsigned x=0;x<h;++x) ref[y*dstPitch+x]=in[(h-1-x)*srcPitch+y];
        } else if (!nxland::blit<2480,1116>(ref.data(),ref.size()*4,dstPitch*4,
                        in,srcWords*4,srcPitch*4,rect,rect,convert,cpuTable.data())) return false;
        const uint64_t c1=now();
        id<MTLCommandBuffer> cmd=[queue commandBuffer];
        id<MTLComputeCommandEncoder> enc=[cmd computeCommandEncoder];
        if (!cmd || !enc) return false;
        [enc setComputePipelineState:pipeline];
        [enc setBuffer:src offset:0 atIndex:0];
        [enc setBuffer:dst offset:0 atIndex:1];
        [enc setBuffer:lut offset:0 atIndex:2];
        [enc setBytes:p length:sizeof p atIndex:3];
        [enc setBytes:&convert length:sizeof convert atIndex:4];
        [enc dispatchThreadgroups:MTLSizeMake((h+15)/16,(w+7)/8,1)
            threadsPerThreadgroup:MTLSizeMake(16,8,1)];
        [enc endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        const uint64_t c2=now();
        if (cmd.status!=MTLCommandBufferStatusCompleted) {
            std::printf("command status=%lu error=%ld\n",(unsigned long)cmd.status,(long)cmd.error.code);
            return false;
        }
        if (std::memcmp(out,ref.data(),dstWords*4)) {
            size_t bad=0,first=dstWords;
            for (size_t n=0;n<dstWords;++n) if (ref[n]!=out[n]) {++bad;first=std::min(first,n);}
            std::printf("mismatch fmt=%u iteration=%u count=%zu first=%zu expected=%08x actual=%08x\n",
                        format,it,bad,first,ref[first],out[first]);
            return false;
        }
        if (it) {cpu[it-1]=(c1-c0)/1.e6;gpu[it-1]=(c2-c1)/1.e6;}
    }
    if (smoke) {puts("small grid 17x13 padding=ok");return true;}
    std::sort(cpu,cpu+runs);
    std::sort(gpu,gpu+runs);
    printf("fmt=%s check=%u pixels_per_frame=%u mismatch=0 guard=ok cpu_ms=%.3f submit_wait_ms=%.3f range_ms=%.3f..%.3f\n",
           format==0?"bgra":format==1?"linear16f":"encoded16f",runs+1,w*h,cpu[runs/2],gpu[runs/2],gpu[0],gpu[runs-1]);
    return true;
}

int main(int argc,char **argv) {
    if (!getuid() || getuid()!=geteuid() || argc!=3 ||
        (strcmp(argv[1],"smoke") && strcmp(argv[1],"frames")) ||
        (strcmp(argv[2],"direct") && strcmp(argv[2],"tiled") && strcmp(argv[2],"compact"))) return 2;
    setvbuf(stdout,nullptr,_IOLBF,0);
    @autoreleasepool {
        id<MTLDevice> device=MTLCreateSystemDefaultDevice();
        if (!device) return 3;
        NSError *error=nil;
        id<MTLLibrary> lib=[device newLibraryWithSource:[NSString stringWithUTF8String:source]
                                                options:nil error:&error];
        const bool compact=!strcmp(argv[2],"compact");
        NSString *entry=compact?@"nxsmall":!strcmp(argv[2],"direct")?@"nxmetal":@"nxgroup";
        id<MTLFunction> f=[lib newFunctionWithName:entry];
        id<MTLComputePipelineState> pipe=f?[device newComputePipelineStateWithFunction:f error:&error]:nil;
        id<MTLCommandQueue> queue=[device newCommandQueue];
        if (!pipe || !queue || pipe.maxTotalThreadsPerThreadgroup<128) {
            printf("pipeline=unavailable code=%ld\n",(long)error.code);
            return 4;
        }
        if (!trial(device,queue,pipe,true,0,compact)) return 5;
        if (!strcmp(argv[1],"frames"))
            for (unsigned i=0;i<3;++i) if (!trial(device,queue,pipe,false,i,compact)) return 6;
    }
    return 0;
}
