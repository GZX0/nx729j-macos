// SPDX-License-Identifier: MIT
// Inside gpupresent::Presenter. Opt-in staged sources only. A desktop mode
// at 2x still hands off a full 2480 x 1116 surface, never 1240 x 558.
id<MTLComputePipelineState> nxBgra_ = nil, nxHalf_ = nil;
bool nxBgraFailed_ = false, nxHalfFailed_ = false;

Result nxRotate(const Frame &frame) {
    const bool linear = frame.format == NGP_RGBA16F_LINEAR;
    const bool encoded = frame.format == NGP_RGBA16F_ENCODED;
    const bool half = linear || encoded;
    if (!half && frame.format != NGP_BGRX8888) return kBadFrame;
    const size_t page = (size_t)getpagesize();
    if (!nx_rotation::valid(frame, scanout_, half, page)) return kBadFrame;
    if (half) {
        if (!pipeline(nxHalf_, nxHalfFailed_, @"nx729j_rotate_convert") || !table(encoded))
            return kNoResource;
    } else if (!pipeline(nxBgra_, nxBgraFailed_, @"nx729j_rotate_bgra")) {
        return kNoResource;
    }
    id<MTLBuffer> src = sourceFor(frame);
    if (!src || src == target_) return kNoResource;
    id<MTLCommandBuffer> commands = [queue_ commandBuffer];
    id<MTLComputeCommandEncoder> encoder = commands ? [commands computeCommandEncoder] : nil;
    if (!encoder) return kNoResource;
    const uint32_t args[] = {frame.width, frame.height,
                             (uint32_t)(frame.stride / 4), (uint32_t)(scanout_.stride / 4)};
    [encoder setComputePipelineState:(half ? nxHalf_ : nxBgra_)];
    [encoder setBuffer:src offset:0 atIndex:0];
    [encoder setBuffer:target_ offset:0 atIndex:1];
    if (half) [encoder setBuffer:tables_[encoded] offset:0 atIndex:2];
    [encoder setBytes:args length:sizeof args atIndex:3];
    [encoder dispatchThreadgroups:MTLSizeMake(70, 310, 1) threadsPerThreadgroup:MTLSizeMake(16, 8, 1)];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    return commands.status == MTLCommandBufferStatusCompleted ? kOk : kGpuFailed;
}
