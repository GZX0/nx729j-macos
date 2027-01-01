// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside ShengExternalDisplay. This gate never writes a DP, PHY,
// CTL or DPU register. A single DPTX worker owns all of those resources.
private:
    IOLock *nxBell;
    bool nxArmed;
    IOBufferMemoryDescriptor *nxCopies[2];
    static nx_desk::Portal &nxPort() {return *nx_desktop_portal();}

    // A successfully attached external service has a permanent reference
    // from the board probe. Serialize the last timer enqueue against stop().
    void nxDisarm() {
        if (!nxBell) return;
        IOLockLock(nxBell);
        nxArmed=false;
        IOLockUnlock(nxBell);
        if (nxPort().visible()) nxPort().reject();
    }
    void nxRelease() {
        if (!nxPort().mayUnmap()) return;
        releaseDirectSlots();
        for (auto &p:nxCopies) OSSafeReleaseNULL(p);
    }
    bool nxDispatch() {
        auto &port=nxPort();
        if (port.halted()) {
            if (connected) handleHotplugOnGate(false);
            nxRelease();
            port.leave();
            return false;
        }
        if (port.state()==nx_desk::Publishing && !port.broken()) {
            handleHotplugOnGate(true);
            if (!connected) port.reject();
        }
        if (!connected || port.state()!=nx_desk::Showing || port.broken()) return false;
        port.heartbeat();
        const unsigned frame=port.view().frames;
        if (frame==lastHandledVblankSeq) return false;
        lastHandledVblankSeq=frame;
        return true;
    }
    // No writes into a displayed or pending buffer, including the first
    // black frame in the worker's reserved SMMU window 7.
    IOBufferMemoryDescriptor *nxTarget(unsigned bytes) {
        constexpr unsigned align=PAGE_SIZE>16384u ? PAGE_SIZE : 16384u;
        if (!bytes || bytes>32u*1024*1024) return nullptr;
        const auto size=(bytes+align-1)&~(align-1);
        for (auto &p:nxCopies) {
            if (p) {
                if ((shownSlot>=0 && directSlots[shownSlot].memory==p) ||
                    (pendingSlot>=0 && directSlots[pendingSlot].memory==p)) continue;
                return p->getLength()==size ? p : nullptr;
            }
            p=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
                static_cast<IOOptionBits>(kIODirectionInOut),size,align);
            if (!p || !p->getBytesNoCopy() || p->getLength()!=size) {
                OSSafeReleaseNULL(p);
                return nullptr;
            }
            bzero(p->getBytesNoCopy(),size);
            return p;
        }
        return nullptr;
    }
    bool nxBounds(OSObject *surface,IOMemoryDescriptor *memory,unsigned width,unsigned height) const {
        if (!surface || !memory || !width || !height ||
            width!=activeWidth || height!=activeHeight ||
            !((width==1920 && height==1080) || (width==1280 && height==720)) ||
            native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||
            memory->getLength()>32u*1024*1024) return false;
        const auto fmt=native_legacy_surface_format(surface);
        const auto planes=native_legacy_surface_planes(surface);
        const auto stride=native_legacy_surface_stride(surface);
        const bool half=extIsHalf(fmt,planes);
        return (half ? !(stride&7u) : extIsBgra(fmt,planes)) &&
            native_legacy_surface_bounds_bpp(width,height,half?8:4,stride,
                native_legacy_surface_allocation(surface),memory->getLength());
    }
    IOBufferMemoryDescriptor *nxConvert(IOMemoryDescriptor *memory,uint64_t row,bool half) {
        auto *dst=nxTarget(activeWidth*activeHeight*4u);
        if (!dst) return nullptr;
        IOMemoryMap *view=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);
        bool ok=false;
        const auto bytes=row*activeHeight;
        if (view && view->getLength()>=bytes && view->getVirtualAddress() &&
            (!half || !(view->getVirtualAddress()&7u))) {
            flush_dcache64(static_cast<addr64_t>(view->getVirtualAddress()),
                           static_cast<unsigned>(bytes),0);
            auto *out=static_cast<uint8_t *>(dst->getBytesNoCopy());
            const auto *in=reinterpret_cast<const uint8_t *>(view->getVirtualAddress());
            const unsigned stride=activeWidth*4u;
            if (out && half) {
                ok=extConvertHalfToBgra(out,dst->getLength(),stride,in,bytes,row,activeWidth,activeHeight);
            } else if (out) {
                for (unsigned y=0;y<activeHeight;++y) memcpy(out+y*stride,in+y*row,stride);
                ok=true;
            }
            if (ok) extCleanDcachePoC(reinterpret_cast<uintptr_t>(out),stride*activeHeight);
        }
        OSSafeReleaseNULL(view);
        return ok ? dst : nullptr;
    }
    bool nxEnqueue(const OriginalLegacySwapRequest *request,OSObject *surface) {
        if (!request || latchRequest || pendingSlot>=0 || nxPort().state()!=nx_desk::Showing ||
            nxPort().broken() || !extProviderReady()) return false;
        int index=-1;
        unsigned stride=activeWidth*4u;
        uint64_t bytes=uint64_t(stride)*activeHeight;
        if (surface) {
            auto *memory=native_legacy_surface_descriptor(surface);
            if (!nxBounds(surface,memory,activeWidth,activeHeight)) return false;
            const auto row=native_legacy_surface_stride(surface);
            const bool half=extIsHalf(native_legacy_surface_format(surface),native_legacy_surface_planes(surface));
            if (!half && !(row&63u) && row<=16384u) {
                stride=static_cast<unsigned>(row);
            } else {
                auto *converted=nxConvert(memory,row,half);
                if (!converted) return false;
                surface=converted;
                memory=converted;
            }
            index=mapDirectSlot(surface,memory);
            if (index<0 || directSlots[index].iova!=nx_dp_mode::window(kExtSmmuSlotBase+index)) return false;
            bytes=memory->getLength();
        }
        const auto slot=index<0?kExtScratchSlot:kExtSmmuSlotBase+index;
        const auto ticket=nxPort().offer(slot,stride,activeWidth,activeHeight,bytes);
        if (!ticket) return false;
        pendingSlot=index;
        latchFrameCount=ticket;
        latchRequest=request;
        transferred=true;
        __atomic_fetch_add(&gExtStats[8],1u,__ATOMIC_RELAXED);
        return true;
    }
public:
    bool nxSignal() {
        if (!nxBell) return false;
        IOLockLock(nxBell);
        const bool ok=nxArmed && vblankTimer && vblankTimer->setTimeoutUS(1)==kIOReturnSuccess;
        IOLockUnlock(nxBell);
        return ok;
    }
private:
