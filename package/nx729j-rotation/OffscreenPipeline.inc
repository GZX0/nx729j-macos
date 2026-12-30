// SPDX-License-Identifier: MIT
// Public Metal fixture used in a standalone process only. A normal macOS
// application has no NativeBridge bare AIR loader. Exercise the staged
// Presenter's real buffer imports and encoding using equivalent native-size
// MSL, with no client or display connection and no private loader calls.
id<MTLLibrary> nxCheckLibrary_ = nil;
bool nxCheckPipeline(__strong id<MTLComputePipelineState> &state, bool &failed, NSString *name) {
    if (state || failed) return state != nil;
    failed = true;
    const char *msl = R"msl(
#include <metal_stdlib>
using namespace metal;
kernel void nx729j_rotate_bgra(device const uint *src [[buffer(0)]], device uint *dst [[buffer(1)]],
                              constant uint4 &p [[buffer(3)]], uint2 q [[thread_position_in_grid]]) {
    if (p.x!=2480 || p.y!=1116 || p.z<2480 || p.w<1116 || q.x>=1116 || q.y>=2480) return;
    dst[q.y*p.w+q.x]=src[(1115u-q.x)*p.z+q.y];
}
kernel void nx729j_rotate_u8(device const uint *src [[buffer(0)]], device uint *dst [[buffer(1)]],
                            device const uchar *table [[buffer(2)]], constant uint4 &p [[buffer(3)]],
                            uint2 q [[thread_position_in_grid]]) {
    if (p.x!=2480 || p.y!=1116 || p.z<4960 || (p.z&1) || p.w<1116 || q.x>=1116 || q.y>=2480) return;
    uint i=(1115u-q.x)*p.z+q.y*2u;
    uint rg=src[i],ba=src[i+1];
    dst[q.y*p.w+q.x]=0xff000000u|(uint(table[rg&65535u])<<16)|(uint(table[rg>>16])<<8)|uint(table[ba&65535u]);
}
)msl";
    NSError *error = nil;
    if (!nxCheckLibrary_)
        nxCheckLibrary_ = [device_ newLibraryWithSource:[NSString stringWithUTF8String:msl] options:nil error:&error];
    id<MTLFunction> f = [nxCheckLibrary_ newFunctionWithName:name];
    state = f ? [device_ newComputePipelineStateWithFunction:f error:&error] : nil;
    if (state && state.maxTotalThreadsPerThreadgroup < 128) state = nil;
    failed = !state;
    return state != nil;
}
