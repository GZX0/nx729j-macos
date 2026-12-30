// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the driver's unaligned SPI resource against fake page mappings.
#include <assert.h>
#include <stdint.h>
#include "NxAdspWatchdog.h"

using IOOptionBits = unsigned;
constexpr IOOptionBits kIOMapInhibitCache = 1, kIOMapReadOnly = 2, kIOMapAnywhere = 4;
static uint64_t granuleBytes;
#define PAGE_SIZE granuleBytes
static uint32_t page[0x4000 / 4];
static uint64_t length;
static unsigned descriptors, mappings;
struct IOMemoryMap {
    uintptr_t getVirtualAddress() const { return reinterpret_cast<uintptr_t>(page); }
    uint64_t getLength() const { return length; }
    void release() { ++mappings; }
} fakeMap;
struct IODeviceMemory {
    static IODeviceMemory *withRange(uint64_t start, uint64_t span) {
        assert(start == 0x17400000 && span == granuleBytes);
        static IODeviceMemory memory;
        return &memory;
    }
    IOMemoryMap *map(IOOptionBits flags) {
        assert(flags == (kIOMapAnywhere | kIOMapReadOnly | kIOMapInhibitCache));
        return length ? &fakeMap : nullptr;
    }
    void release() { ++descriptors; }
};
#include "NxPdcMap.inc"

int main() {
    using Pin = nx_adsp::Pdc6;
    page[0x12c / 4] = 0x40;
    for (granuleBytes = 4096; granuleBytes <= 16384; granuleBytes *= 4) {
        descriptors = mappings = 0;
        Window w{};
        auto open = [&]() {
            return mapWindow(w, Pin::spiBase, Pin::spiBytes, kIOMapReadOnly | kIOMapInhibitCache);
        };
        length = granuleBytes;
        assert(open() && Pin::spiLevel(rd(w, Pin::spiOffset)) == 1);
        unmap(w);
        assert(!w.va && !w.map && descriptors == 1 && mappings == 1);
        length = 0xf0 + 0x64 - 1;
        assert(!open() && !w.va && !w.map && descriptors == 2 && mappings == 2);
        length = 0;
        assert(!open() && !w.va && !w.map && descriptors == 3 && mappings == 2);
    }
}
