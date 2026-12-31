// SPDX-License-Identifier: MIT
// Exercise the production loop, including Mach region checks and Metal,
// with ordinary allocations. No real IOService can be opened by this test.
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "RotationProtocol.h"
#include "../GopFramebuffer/NativeHalfCodes.h"
#include "NxLandscape.h"
namespace {
constexpr size_t width = 2480, height = 1116, pitch = 1120 * 4;
constexpr uint32_t guard = 0x8f30e742;
constexpr uint64_t panelBytes = pitch * width;
constexpr uint64_t sourceBytes = 2496 * 8 * height;
uint32_t *pixels, *src;
size_t scanLen;
unsigned supplied, submits, reports, unmaps, closes;
enum Test { Normal, Stale, Short, Old, FailComplete } test;
NGPSwap current;
bool idle;
void finishTest();

static kern_return_t mapped(io_connect_t, uint32_t type, task_port_t, mach_vm_address_t *address,
                            mach_vm_size_t *bytes, uint32_t) {
    assert(type == NGP_MEMORY_SCANOUT_RW);
    *address = reinterpret_cast<uintptr_t>(pixels);
    *bytes = panelBytes;
    return KERN_SUCCESS;
}
static kern_return_t unmap(io_connect_t, uint32_t type, task_port_t, mach_vm_address_t addr) {
    assert(type == NGP_MEMORY_SCANOUT_RW && addr == reinterpret_cast<uintptr_t>(pixels));
    ++unmaps;
    return KERN_SUCCESS;
}
static kern_return_t closeTest(io_connect_t) { ++closes; return KERN_SUCCESS; }
static kern_return_t call(io_connect_t, uint32_t selector, const void *in, size_t inSize, void *out, size_t *outSize) {
    if (selector == NGP_METHOD_MODE) {
        assert(!in && !inSize && *outSize == sizeof(NGPMode));
        *static_cast<NGPMode *>(out) = {test == Old ? unsigned(NGP_VERSION) : nx_rotation::kABI,
                                       NGP_BGRX8888,height,width,pitch,panelBytes};
    } else if (selector == NGP_METHOD_WAIT_SWAP) {
        assert(inSize == sizeof(NGPWait) && *outSize == sizeof(NGPSwap) && static_cast<const NGPWait *>(in)->timeout_ms);
        if (!idle) { idle = true; return kIOReturnTimeout; }
        ++supplied;
        unsigned fmt = (supplied - 1) % 3 + 1;
        size_t stride = fmt == 1 ? 2496 * 4 : 2496 * 8;
        current = {supplied,reinterpret_cast<uintptr_t>(src),stride*height - (test == Short),stride,width,height,fmt,7};
        src[29*supplied] = supplied * 478301;
        std::fill(pixels,pixels+scanLen/4,guard);
        *static_cast<NGPSwap *>(out) = current;
    } else if (selector == nx_rotation::kBegin) {
        assert(!out && !outSize && inSize == sizeof(uint64_t) && *static_cast<const uint64_t *>(in)==current.sequence);
        assert(++submits == supplied);
        if (test == Stale) return kIOReturnNotReady;
    } else {
        assert(selector == NGP_METHOD_COMPLETE_SWAP && !out && !outSize && inSize == sizeof(NGPComplete));
        const auto &q = *static_cast<const NGPComplete *>(in);
        assert(!q.reserved && q.sequence==current.sequence && (q.status != 0) == (test == Short));
        assert(++reports == supplied);
        if (test == FailComplete) return kIOReturnNotOpen;
        if (test == Short) return KERN_SUCCESS;
        assert(test == Normal && submits == reports);
        uint8_t table[32768];
        for (unsigned i=0;i<32768;++i) table[i]=native_half::code(i,current.format==NGP_RGBA16F_ENCODED);
        const uint32_t rect[]={0,0,width,height};
        std::vector<uint32_t> ref(scanLen/4,guard);
        assert((nxland::blit<width,height>(ref.data(),panelBytes,pitch,src,current.bytes,current.stride,rect,rect,
                                          current.format!=NGP_BGRX8888,table)));
        assert(!memcmp(pixels,ref.data(),scanLen));
        if (reports==6) finishTest();
    }
    return KERN_SUCCESS;
}
}
#define IOConnectCallStructMethod call
#define IOConnectMapMemory64 mapped
#define IOConnectUnmapMemory64 unmap
#define IOServiceClose closeTest
#define main productionEntryPoint
#include "DesktopRotation.mm"
#undef main
namespace {
void finishTest() { stopping=1; }
}
int main() {
    if (!getuid() || getuid()!=geteuid()) return 2;
    setvbuf(stdout,nullptr,_IOLBF,0);
    const size_t page = getpagesize();
    auto rounded=[page](size_t n) { return (n+page-1)&~(page-1); };
    scanLen=rounded(panelBytes);
    assert(!posix_memalign(reinterpret_cast<void **>(&pixels),page,scanLen));
    assert(!posix_memalign(reinterpret_cast<void **>(&src),page,rounded(sourceBytes)));
    for (size_t i=0;i<sourceBytes/4;++i) src[i]=uint32_t(i*2654435761u+(i>>8));
    for (auto scenario:{Normal,Stale,Short,Old,FailComplete}) @autoreleasepool {
        test=scenario;
        supplied=submits=reports=unmaps=closes=0;
        stopping=0;
        idle=false;
        {
            Connection c;
            c.port=1;
            auto device=MTLCreateSystemDefaultDevice();
            assert(device);
            assert(process(c,device)==(test!=Normal));
        }
        assert(closes==1 && unmaps==(test!=Old));
        assert(supplied==(test==Normal?6u:test==Old?0u:1u));
        assert(reports==(test==Stale?0u:supplied));
        assert(submits==(test==Short?0u:supplied));
        if(test==Short || test==Stale)
            assert(std::all_of(pixels,pixels+scanLen/4,[](uint32_t p){return p==guard;}));
        printf("loop=%d frames=%u submits=%u reports=%u unmaps=%u close=%u ok\n",test,supplied,submits,reports,unmaps,closes);
    }
    free(pixels);free(src);
    puts("desktop=ok frames=6 mismatch=0 stale=untouched short=untouched old=closed failed_ipc=closed");
}
