// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the real /chosen reader with memory-backed ranges and a recording GPU.
#include <assert.h>
#include <stdint.h>
#include <string.h>

using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr int gIODTPlane = 0;
#define OSDynamicCast(type, object) (object)
#define IOLog(...) ((void)0)
#ifndef __APPLE__
#define weak_import weak
#endif

struct Run { uint64_t base, size; };
static Run input, output[4];
static unsigned count;
struct OSData {
    unsigned getLength() { return sizeof input; }
    void *getBytesNoCopy() { return &input; }
};
struct IORegistryEntry {
    static IORegistryEntry *fromPath(const char *path, int) {
        assert(!strcmp(path, "/chosen"));
        static IORegistryEntry chosen;
        return &chosen;
    }
    OSData *getProperty(const char *key) {
        assert(!strcmp(key, "darwinboot-memory-outside"));
        static OSData data;
        return &data;
    }
    void release() {}
};
#include "GpuMemoryPool.cpp"

extern "C" { uint32_t ml_outside_memory_pages; }
extern "C" IOReturn native_adreno_pool_add(uint64_t base, uint64_t size) {
    assert(count < 4);
    output[count++] = {base, size};
    return kIOReturnSuccess;
}

static void probe(uint64_t base, uint64_t size, unsigned expected, uint64_t reserved = 0) {
    input = {base, size};
    count = 0;
    native_gpu_pool_reserved_kib = 0;
    sheng_gpu_pool_probe();
    assert(count == expected);
    assert(native_gpu_pool_reserved_kib == reserved / 1024);
}

int main() {
    constexpr uint64_t start = 0x9e980000, end = 0xa2a80000;
    constexpr uint64_t span = end - start, mib = 1u << 20;
    probe(UINT64_MAX - mib + 1, mib, 0);
    probe(start - mib, mib, 1);
    assert(output[0].base == start - mib && output[0].size == mib);
    probe(end, mib, 1);
    assert(output[0].base == end && output[0].size == mib);
    // Existing MPSS exclusion applies to all boards.
    probe(0x9b000000 - mib, 2 * mib, 1, mib);
    assert(output[0].base == 0x9b000000 && output[0].size == mib);
#if defined(NX729J_ADSP) && NX729J_ADSP
    probe(start, span, 0, span);
    probe(start - mib, 2 * mib, 1, mib);
    assert(output[0].base == start - mib && output[0].size == mib);
    probe(end - mib, 2 * mib, 1, mib);
    assert(output[0].base == end && output[0].size == mib);
    probe(start - mib, span + 3 * mib, 2, span);
    assert(output[0].base == start - mib && output[0].size == mib);
    assert(output[1].base == end && output[1].size == 2 * mib);
#else
    probe(start - mib, span + 3 * mib, 1);
    assert(output[0].base == start - mib && output[0].size == span + 3 * mib);
#endif
    ml_outside_memory_pages = 1;
    probe(end, mib, 0);
}
