// SPDX-License-Identifier: MIT
// NX729J only. A privileged, single-consumer Metal worker. The kernel owns
// the frame queue, producer synchronization, cancellation and CPU fallback.
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <mach/mach_vm.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include "GpuScanoutPresenter.h"
#include "RotationProtocol.h"

namespace {
using namespace nx_rotation;
volatile sig_atomic_t stopping = 0;
void stop(int) { stopping = 1; }
void stuck(int) { _exit(76); }

// Do not print pixels, addresses or client identifiers.
static int failure(const char *stage, uint32_t detail = 0) {
    fprintf(stderr, "nx729j-rotate: %s (0x%x)\n", stage, detail);
    return 1;
}

static size_t checkedExtent(uint64_t addr, uint64_t bytes, uint64_t reported, bool writable) {
    mach_vm_address_t region = addr;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info = {};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    kern_return_t status = mach_vm_region(mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64,
        reinterpret_cast<vm_region_info_t>(&info), &count, &object);
    if (MACH_PORT_VALID(object)) mach_port_deallocate(mach_task_self(), object);
    const vm_prot_t required = VM_PROT_READ | (writable ? VM_PROT_WRITE : 0);
    if (status != KERN_SUCCESS || count != VM_REGION_BASIC_INFO_COUNT_64 ||
        (info.protection & required) != required) return 0;
    return importLength(addr, bytes, reported, region, size, getpagesize());
}

struct Connection {
    io_connect_t port = IO_OBJECT_NULL;
    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    Connection() = default;
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;
    ~Connection() {
        if (address) IOConnectUnmapMemory64(port, NGP_MEMORY_SCANOUT_RW, mach_task_self(), address);
        if (port) IOServiceClose(port);
    }
    bool begin(uint64_t seq) {
        return !stopping && IOConnectCallStructMethod(port, kBegin, &seq, sizeof seq, nullptr, nullptr) == KERN_SUCCESS;
    }
    bool complete(const NGPComplete &q) {
        return IOConnectCallStructMethod(port, NGP_METHOD_COMPLETE_SWAP, &q, sizeof q, nullptr, nullptr) == KERN_SUCCESS;
    }
};

static int process(Connection &link, id<MTLDevice> device) {
    NGPMode mode = {};
    size_t out = sizeof mode;
    kern_return_t err = IOConnectCallStructMethod(link.port, NGP_METHOD_MODE, nullptr, 0, &mode, &out);
    if (err || out != sizeof mode || !modeOK(mode)) return failure("mode", err);
    err = IOConnectMapMemory64(link.port, NGP_MEMORY_SCANOUT_RW, mach_task_self(),
                               &link.address, &link.size, kIOMapAnywhere);
    if (err) return failure("map", err);
    const size_t extent = checkedExtent(link.address, mode.bytes, link.size, true);
    if (!extent) return failure("panel extent");
    gpupresent::Scanout panel{reinterpret_cast<void *>(link.address), extent, mode.stride, 1116, 2480};
    gpupresent::Presenter presenter(device, panel);
    // No swap has been offered yet. Compile both shaders and both tables now.
    if (!presenter.prepareDesktop()) return failure("Metal prepare");
    fprintf(stderr, "nx729j-rotate: ready v1 pitch=%llu\n", (unsigned long long)mode.stride);
    while (!stopping) @autoreleasepool {
        NGPSwap frame = {};
        NGPWait wait = {750};
        out = sizeof frame;
        err = IOConnectCallStructMethod(link.port, NGP_METHOD_WAIT_SWAP, &wait, sizeof wait, &frame, &out);
        if (err == kIOReturnTimeout) continue;
        if (err || out != sizeof frame || !frame.sequence) return failure("wait", err);

        // A hung submit cannot block the display indefinitely. A process
        // exit also closes the user client, releasing its outstanding swap.
        alarm(3);
        using Job = Lease<Connection>;
        Job job{link, frame.sequence};
        const size_t bytes = frameOK(frame) ? checkedExtent(frame.address, frame.bytes, frame.bytes, false) : 0;
        gpupresent::Result result = gpupresent::kBadFrame;
        if (bytes) {
            gpupresent::Frame src{reinterpret_cast<void *>(frame.address), bytes, frame.stride,
                                  frame.width, frame.height, frame.reserved, frame.format};
            result = presenter.rotateDesktop(src, Job::take, &job);
        }
        const bool ok = job.finish(static_cast<uint32_t>(result));
        alarm(0);
        if (!ok) return failure("frame", result);
    }
    return 0;
}

static int run() {
    if (getuid() || geteuid()) return failure("root required");
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    signal(SIGALRM, stuck);
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGALRM);
    if (sigprocmask(SIG_UNBLOCK, &signals, nullptr)) return failure("watchdog");
    // Only the new board service presents this property. On rollback the
    // persisted launch job exits without ever opening the old presenter.
    for (int attempt = 0; attempt != 60 && !stopping; ++attempt) @autoreleasepool {
        io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NativeGOPPresenter"));
        if (!service) { sleep(1); continue; }
        id tag = CFBridgingRelease(IORegistryEntryCreateCFProperty(service, CFSTR("NX729JRotationABI"), nullptr, 0));
        if (![tag isKindOfClass:NSNumber.class] || [tag unsignedIntValue] != kABI) {
            IOObjectRelease(service);
            return 0;
        }
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) { IOObjectRelease(service); sleep(1); continue; }
        if (![NSStringFromClass([device class]) isEqualToString:@"NMV2MetalDevice"] &&
            [device.name rangeOfString:@"Adreno" options:NSCaseInsensitiveSearch].location == NSNotFound) {
            IOObjectRelease(service);
            return failure("unsupported GPU");
        }
        Connection link;
        kern_return_t result = IOServiceOpen(service, mach_task_self(), kABI, &link.port);
        IOObjectRelease(service);
        if (result != KERN_SUCCESS) return failure("open", result);
        return process(link, device);
    }
    return 0;
}
} // namespace

int main() {
    @autoreleasepool {
        @try { return run(); }
        @catch (NSException *) { return failure("Metal exception"); }
    }
}
