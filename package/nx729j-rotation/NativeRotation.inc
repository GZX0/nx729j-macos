// SPDX-License-Identifier: MIT
// Inside gpupresent::Presenter. Opt-in staged sources only. A desktop mode
// at 2x still hands off a full 2480 x 1116 surface, never 1240 x 558.
id<MTLComputePipelineState> nxBgra_ = nil, nxHalf_ = nil;
bool nxBgraFailed_ = false, nxHalfFailed_ = false;
id<MTLBuffer> nxCodes_[2] = {nil, nil};

// The optional client opens before it asks the kernel for a frame. Do not
// make the producer wait while Metal compiles or the CPU builds the LUTs.
// Failure stays local to the affected format; nxRotate checks it each time.
void nxPrepare() {
    if (!ready() || scanout_.width != 1116 || scanout_.height != 2480) return;
    (void)pipeline(nxBgra_, nxBgraFailed_, @"nx729j_rotate_bgra");
    if (pipeline(nxHalf_, nxHalfFailed_, @"nx729j_rotate_u8")) {
        (void)nxTable(false);
        (void)nxTable(true);
    }
}

id<MTLBuffer> nxTable(bool encoded) {
    if (nxCodes_[encoded]) return nxCodes_[encoded];
    id<MTLBuffer> buffer = [device_ newBufferWithLength:65536 options:MTLResourceStorageModeShared];
    if (!buffer || !buffer.contents || buffer.length < 65536) return nil;
    auto *codes = static_cast<uint8_t *>(buffer.contents);
    for (unsigned bits = 0; bits < 65536; ++bits)
        codes[bits] = native_half::code(static_cast<uint16_t>(bits), encoded);
    nxCodes_[encoded] = buffer;
    return buffer;
}

Result nxRotate(const Frame &frame, bool (*begin)(void *) = nullptr, void *context = nullptr) {
    const bool linear = frame.format == NGP_RGBA16F_LINEAR;
    const bool encoded = frame.format == NGP_RGBA16F_ENCODED;
    const bool half = linear || encoded;
    if (!half && frame.format != NGP_BGRX8888) return kBadFrame;
    const size_t page = (size_t)getpagesize();
    if (!nx_rotation::valid(frame, scanout_, half, page)) return kBadFrame;
    if (half) {
        if (!pipeline(nxHalf_, nxHalfFailed_, @"nx729j_rotate_u8") || !nxTable(encoded))
            return kNoResource;
    } else if (!pipeline(nxBgra_, nxBgraFailed_, @"nx729j_rotate_bgra")) {
        return kNoResource;
    }
    id<MTLBuffer> src = sourceFor(frame);
    if (!src || src == target_ || src.length < frame.bytes || target_.length < scanout_.bytes)
        return kNoResource;
    id<MTLCommandBuffer> commands = [queue_ commandBuffer];
    id<MTLComputeCommandEncoder> encoder = commands ? [commands computeCommandEncoder] : nil;
    if (!encoder) return kNoResource;
    const uint32_t args[] = {frame.width, frame.height,
                             (uint32_t)(frame.stride / 4), (uint32_t)(scanout_.stride / 4)};
    [encoder setComputePipelineState:(half ? nxHalf_ : nxBgra_)];
    [encoder setBuffer:src offset:0 atIndex:0];
    [encoder setBuffer:target_ offset:0 atIndex:1];
    if (half) [encoder setBuffer:nxCodes_[encoded] offset:0 atIndex:2];
    [encoder setBytes:args length:sizeof args atIndex:3];
    [encoder dispatchThreadgroups:MTLSizeMake(70, 310, 1) threadsPerThreadgroup:MTLSizeMake(16, 8, 1)];
    [encoder endEncoding];
    // Last operation before submission. The kernel may have withdrawn
    // this exact frame while the source was imported or commands encoded.
    if (begin && !begin(context)) return kGpuFailed;
    [commands commit];
    [commands waitUntilCompleted];
    return commands.status == MTLCommandBufferStatusCompleted ? kOk : kGpuFailed;
}
