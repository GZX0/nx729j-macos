// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DPTX0 AUX. Linux 6.18.66 drivers/gpu/drm/msm/dp/{dp_aux.c,dp_reg.h}.
// Discovery has no DPCD writes. A distinct, explicitly requested training
// session can use fixed link commands. No arbitrary payload or DMA.
#pragma once
#include "NxDpMode.h"

namespace nx_dp_aux {
constexpr unsigned dp=0x0ae90000, aux=dp+0x200, irq=dp+0x20;
constexpr unsigned fifo=aux+0x34, trans=aux+0x38;
constexpr unsigned all=SHENG_DP_INTR_AUX_ALL;
static_assert(dp==SHENG_DP_MMIO_BASE && aux-dp==SHENG_DP_AUX_OFF &&
              SHENG_DP_INTR_STATUS==0x20 && SHENG_DP_AUX_DATA==0x34 && SHENG_DP_AUX_TRANS_CTRL==0x38);
struct Sink {
    enum Error : unsigned { None, Lost, Limit, Address, Interrupt, Timeout, Nack, Index, Data, Timing, Service };
    unsigned frames=0, returned=0, deferred=0, status=0;
    unsigned edid=0, count=0, rate=0, lanes=0, modes=0, width=0, height=0, hz=0;
    Error error=None;
    bool converter=false;
    // Compare only the already public receiver capabilities. Never
    // retain EDID strings or serials across independent operations.
    bool matches(const Sink &prior) const {
        return !error && !prior.error && edid && modes && edid==prior.edid &&
               count==prior.count && rate==prior.rate && lanes==prior.lanes &&
               modes==prior.modes && width==prior.width && height==prior.height &&
               hz==prior.hz && converter==prior.converter;
    }
    void clearResult() {
        edid=count=rate=lanes=modes=width=height=hz=0;
        converter=false;
    }
};

// Allocate in the serialized worker's backing storage, not on the kernel
// stack. Erase serial numbers, strings and capabilities after selection.
struct Scratch {
    ShengDpStatusSnapshot snap{};
    uint8_t raw[512]{}, caps[16]{};
    void erase() { memset(this,0,sizeof(*this)); }
};
template<class IO,class Source> class Training;
template<class IO>
struct Transfer {
    IO &io;
    Sink &result;
    Scratch &scratch;
    int fail(Sink::Error e) {
        if (!result.error) result.error=e;
        return -4;
    }
    // Discovery only sends writes for the one-byte E-DDC offset and
    // segment selects from eddc(). No remote addresses from sysctls.
    static bool access(bool native,bool read,unsigned address,const uint8_t *data,
                       unsigned n,bool more) {
        if (!data || !n || n>16) return false;
        if (native) return read && !more &&
            (((address==0 || address==0x2200) && n==15) || (address==0x200 && n==1) ||
            (address>=0x80 && address<=0xb0 && !(address&15) && address+n<=0xbc));
        if (read) return !more && address==0x50 && n==16;
        return more && n==1 && ((address==0x30 && *data==1) || (address==0x50 && !(*data&15)));
    }
    int send(bool native,bool read,unsigned address,uint8_t *data,unsigned n,bool more) {
        if (result.error) return -4;
        if (!access(native,read,address,data,n,more)) return fail(Sink::Address);
        return packet(native,read,address,data,n,more);
    }
private:
    template<class,class> friend class Training;
    int packet(bool native,bool read,unsigned address,uint8_t *data,unsigned n,bool more) {
        if (result.error || !data || !n || n>16 || address>0xfffff) return fail(Sink::Address);
        if (result.frames>=240) return fail(Sink::Limit);
        if (read) memset(data,0,n);
        unsigned status=0, value=0;
        if (!io.attached() || !io.load(trans,value) || (value&0x200) || !io.load(irq,status))
            return fail(Sink::Lost);
        // Shared AHB interrupt register. Acknowledge only our completion,
        // never capture an enabled interrupt or consume a stale packet.
        if (status&(all|(all<<2))) return fail(Sink::Interrupt);
        const uint8_t hdr[4]={uint8_t((address>>16)|(read?0x10u:0u)),uint8_t(address>>8),
                              uint8_t(address),uint8_t(n-1)};
        for (unsigned i=0;i<4+(read?0:n);++i) {
            const unsigned byte=i<4 ? hdr[i] : data[i-4];
            if (!io.store(fifo,(i?0u:1u<<31)|(byte<<8))) return fail(Sink::Lost);
        }
        // On SM8550 dp_aux has a 0xc0-byte window at 0x0ae90200.
        // The interrupt aliases here differ from the QMP v6 registers.
        if (!io.store(trans,0) || !io.load(aux+0xbc,value) ||
            !io.store(aux+0x4c,0x1f) || !io.store(aux+0x4c,0x9f) || !io.store(aux+0x4c,0) ||
            !io.attached() || !io.store(trans,0x200|(native?0:0x100)|(more?0x800:0))) return fail(Sink::Lost);
        ++result.frames;
        result.status=0;
        for (unsigned i=0;i<2500;++i) {
            if (!io.load(irq,status)) return fail(Sink::Lost);
            if (status&(all<<2)) return fail(Sink::Interrupt);
            if ((result.status=status&all)) break;
            io.delayUs(20);
        }
        status=result.status;
        if ((status && !io.store(irq,status<<1)) || !io.store(trans,0)) return fail(Sink::Lost);
        if (!status) return fail(Sink::Timeout);
        if (status==SHENG_DP_INTR_I2C_DEFER && !native) {++result.deferred;return -2;}
        if (status!=SHENG_DP_INTR_AUX_DONE)
            return fail(status&(SHENG_DP_INTR_I2C_NACK|SHENG_DP_INTR_NACK_DEFER|SHENG_DP_INTR_I2C_DEFER) ?
                        Sink::Nack : Sink::Interrupt);
        uint8_t incoming[16]{};
        if (read) {
            if (!io.store(fifo,0x80000001) || !io.load(fifo,value)) return fail(Sink::Lost);
            for (unsigned i=0;i<n;++i) {
                if (!io.load(fifo,value)) return fail(Sink::Lost);
                if (((value>>16)&0xff)!=i) return fail(Sink::Index);
                incoming[i]=uint8_t(value>>8);
            }
        }
        if (!io.attached()) return fail(Sink::Lost);
        if (read) memcpy(data,incoming,n);
        ++result.returned;
        return int(n);
    }
    // DPCD DEVICE_SERVICE_IRQ_VECTOR. A pending request requires
    // protocol-specific handling outside this SST path. Never ACK it
    // by writing back, and never proceed to training while it is set.
    bool noService() {
        uint8_t cause=255;
        if (packet(true,true,0x201,&cause,1,false)!=1) return false;
        if (cause) {fail(Sink::Service);return false;}
        return true;
    }
public:
    // Independent bounded heartbeat for a link already in video mode.
    // It has its own packet counters and no EDID writes or retraining.
    bool verifyVideo(unsigned lanes,bool converter) {
        if ((lanes!=2 && lanes!=4) || result.frames || result.error || !noService()) return false;
        uint8_t count=0,st[6]{};
        if (converter && (packet(true,true,0x200,&count,1,false)!=1 || (count&0xbf)!=1)) return false;
        return packet(true,true,0x202,st,6,false)==6 && !(st[2]&0x40) &&
               sheng_dp_check_cr(st,lanes) && sheng_dp_check_eq(st,lanes) && io.attached();
    }
    bool discover(bool attention=false,unsigned available=4) {
        return discover([](const ShengDpStatusSnapshot &,const uint8_t *) {return true;},attention,available);
    }
    template<class Accept>
    bool discover(Accept accept,bool attention=false,unsigned available=4) {
        result={};
        scratch.erase();
        if (available!=2 && available!=4) {fail(Sink::Timing);return false;}
        auto current=[&]() {return !result.error && io.attached();};
        auto native=[&](unsigned a,uint8_t *p,unsigned n){return send(true,true,a,p,n,false)==int(n);};
        auto transfer=[&](bool r,unsigned a,uint8_t *p,unsigned n,bool more){return send(false,r,a,p,n,more);};
        auto block=[&](unsigned i,uint8_t *p) {
            return nx_dp_mode::eddc(i,p,transfer,current,[&](){io.delayUs(500);});
        };
        auto &s=scratch.snap;
        ShengDpTiming selection{};
        bool ok=(!attention || noService()) &&
                nx_dp_mode::discover(s,scratch.caps,scratch.raw,native,block,current) &&
                (!attention || noService());
        if (!ok) fail(current() ? Sink::Data : Sink::Lost);
        else if (!nx_dp_mode::pick(s.edid,s.dpcd.max_lanes<available?s.dpcd.max_lanes:available,
                                   s.dpcd.max_link_rate_khz,selection)) {
            fail(Sink::Timing);
            ok=false;
        } else if (!current()) {fail(Sink::Lost);ok=false;}
        if (ok) {
            result.edid=s.edid_bytes; result.rate=s.dpcd.max_link_rate_khz;
            result.lanes=s.dpcd.max_lanes; result.modes=s.edid.mode_count;
            result.count=s.sink_count; result.converter=s.dpcd.downstream_present!=0;
            result.width=selection.h_active; result.height=selection.v_active; result.hz=selection.refresh_hz;
            if (!accept(s,scratch.caps)) {result.clearResult();ok=false;}
        }
        scratch.erase();
        return ok;
    }
};
} // namespace nx_dp_aux
