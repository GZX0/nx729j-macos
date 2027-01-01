// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J SE8 and Hub 3/4/5. Host candidate: no physical IO provider.
// The eventual owner must exclusively prepare a 400 kHz polled engine.
// Only fixed, non-clearing register reads. No generic client access,
// pin/clock setup, interrupt enable, DMA, GPIO, bus-clear or chip writes.
#pragma once
#include "GeniI2c.h"
#include "NxGameSwitch.h"
#include "NxAccessoryPads.h"

namespace nx_accessory {
enum class Target : unsigned { LeftTrigger, RightTrigger, RightMotor, LeftMotor, Amplifiers };
constexpr nx_game::Route amp[]={{0x990000,0x34,122,121},{0x990000,0x35,124,123}};
constexpr unsigned bus(Target t) { return t==Target::Amplifiers?2u:unsigned(t); }
constexpr unsigned irq[]={373,467,468,469}; // GIC SPI indices, not INTIDs
constexpr bool trigger(Target t) { return t==Target::LeftTrigger || t==Target::RightTrigger; }
constexpr bool haptic(Target t) { return t==Target::LeftMotor || t==Target::RightMotor; }
constexpr nx_game::Route route(Target t) {
    return trigger(t)?nx_game::shoulder[unsigned(t)]:haptic(t)?nx_game::motor[t==Target::RightMotor]:
           t==Target::Amplifiers?amp[0]:nx_game::Route{};
}

// A cached nxprobe observation does not establish a lease. The owner must
// validate the complete live grant at acquisition and fence revocation
// against every read/write. No role can transfer ownership between calls.
struct Lease {
    Target target=Target::LeftTrigger;
    uint64_t generation=0;
    nx_game::Route device{};
    unsigned spi=0, clockHz=0, sourceHz=0, l9bUv=0;
    nx_pads::Observation pads{};
    bool exclusive=false, pinsHeld=false, irqMaskedReserved=false, noDma=false;
    bool wrapperHeld=false, powerStable=false, clockHeld=false, interconnectHeld=false;
    bool resetsReleased=false, peersParked=false, readOnlyAuthorized=false;
    bool configured=false, se8AlternatesDetached=false, rtl=false;
    bool valid() const {
        const unsigned b=bus(target);
        if (b>=4 || !generation || !nx_game::match(device,route(target)) ||
            spi!=irq[b] || clockHz!=400000 || sourceHz!=19200000 ||
            !(pads.mux() & pads.gates() & (1u<<b)) || rtl!=(b!=0) ||
            !exclusive || !pinsHeld || !irqMaskedReserved || !noDma ||
            !wrapperHeld || !powerStable || !clockHeld || !interconnectHeld ||
            !peersParked || !configured || !resetsReleased || !readOnlyAuthorized) return false;
        // SE8 aliases SPI and I3C at 0x880000. Its GPI route cannot be
        // inferred from the Hub. L9B is shared by the trigger pair.
        if (!b && !se8AlternatesDetached) return false;
        return !trigger(target) || (l9bUv>=2960000 && l9bUv<=3008000);
    }
};

struct Result {
    enum Error : unsigned { None, Denied, Busy, Config, Revoked, Io, Timeout,
        Unexpected, BusError, WrongChip, Unconfigured, Changed, Invalid, Unresolved };
    Error error=Denied;
    bool touched=false, retired=false, cancelled=false, aborted=false;
    unsigned transfers=0;
    nx_game::Shoulder shoulder{};
    uint16_t motorId=0, revision[2]{};
    uint8_t motorState=0;
    bool usable() const { return error==None && touched && retired; }
    bool ownerRequired() const { return touched && !retired; }
};

// Implemented as one bounded operation per worker. IO.holds(key,target)
// must protect all resources in Lease and serialize against shared users.
// All I/O uses 32-bit offsets relative to the exact SE base in the grant.
template<class IO> class Probe final {
    using R=Result;
    IO &io;
    Lease lease{};
    R r{};
    bool used=false, lost=false, issued=false, stretch=false;
    uint32_t current=0;
    uint64_t start=0,last=0;
    enum : unsigned {
        Lines=0x908, Secondary=1<<12, SecondaryIrq=0x640, SecondaryEnable=0x644, Gsi=0xe18,
        LastBit=1u<<31, TxNotEmpty=1u<<21, Tx=GENI_M_TX_WATERMARK, Done=GENI_M_CMD_DONE,
        Rx=GENI_M_RX_WATERMARK|GENI_M_RX_LAST, TotalUs=30000, UnitUs=2500,
        // Only the subset used by a short master transfer.
        Normal=Tx|Done|Rx|TxNotEmpty, KnownErrors=GENI_M_ERRORS|(3u<<24)|(3u<<28)
    };
    bool fail(R::Error e) { if (!lost && r.error==R::None) r.error=e; return false; }
    bool lose(R::Error e) { r.error=e; lost=true; return false; }
    bool hold() {
        return !lost && (io.holds(lease.generation,lease.target) || lose(R::Revoked));
    }
    bool read(unsigned reg,unsigned &v) {
        if (!hold()) return false;
        if (!io.read(reg,v) || (reg!=GENI_RX_FIFO && v==UINT32_MAX)) return lose(R::Io);
        return hold();
    }
    bool at(unsigned reg,unsigned want) {
        unsigned v=0;
        return read(reg,v) && v==want;
    }
    bool write(unsigned reg,unsigned v) {
        if (!hold()) return false;
        r.touched=true;
        r.retired=false;
        if (!io.write(reg,v)) return lose(R::Io);
        io.fence();
        return hold();
    }
    bool clock(uint64_t base,unsigned span) {
        const auto now=io.nowUs();
        if (now<last || now<base || now-base>=span) return fail(R::Timeout);
        last=now;
        return true;
    }
    bool inTime(uint64_t begin) {
        return clock(begin,UnitUs) && (last-start<TotalUs || fail(R::Timeout));
    }
    bool config() {
        unsigned rev=0,disabled=0,hw0=0,hw1=0;
        if (!read(GENI_FW_REVISION,rev) || ((rev>>8)&255u)!=GENI_PROTO_I2C) return false;
        // The three SM8550 I2C master hub engines have a fixed FIFO
        // interface and no HW_PARAM_0. A transaction fits in one word.
        // SE8 can instead be GPI-only, so both parameters are mandatory.
        if (!lease.rtl) {
            if (!read(GENI_IF_DISABLE,disabled) || (disabled&1) ||
                !read(GENI_HW_PARAM_0,hw0) || !read(GENI_HW_PARAM_1,hw1)) return false;
            const unsigned params[]={hw0,hw1};
            for (auto hw:params)
                if (((hw>>24)&63)!=32 || ((hw>>16)&255)<2 || ((hw>>16)&255)>63) return false;
        }
        // i2c-msm-geni.ko: 400000, div 2, SCL high 7, low 10, cycle 24.
        // geni_se_config_packing(8,4,true,true,true) for I2C, not UART.
        constexpr unsigned expected[][2]={
            {GENI_DMA_MODE,0},{Gsi,0},{GENI_SE_IRQ_EN,0},{GENI_M_IRQ_EN,0},{SecondaryEnable,0},
            {GENI_CLK_CFG,0x21},{GENI_SCL_COUNTERS,(7u<<20)|(10u<<10)|24u},
            {GENI_BYTE_GRAN,0},{GENI_TX_PACK0,0x7f8fe},{GENI_TX_PACK1,0xffefe},
            {GENI_RX_PACK0,0x7f8fe},{GENI_RX_PACK1,0xffefe}
        };
        for (const auto &f:expected) if (!at(f[0],f[1])) return false;
        return true;
    }
    bool idle(bool high) {
        unsigned st=0,pins=0;
        if (!read(GENI_STATUS,st) || (st&(GENI_M_CMD_ACTIVE|Secondary)) ||
            !at(GENI_M_IRQ_STATUS,0) || !at(SecondaryIrq,0) ||
            !at(GENI_TX_FIFO_STATUS,0) || !at(GENI_RX_FIFO_STATUS,0) || !at(GENI_TX_WATERMARK,0))
            return false;
        return !high || (read(Lines,pins) && (pins&3)==3);
    }
    bool startCommand(unsigned op,unsigned addr) {
        current=(op<<27)|(addr<<9)|(op==GENI_OP_WRITE?GENI_STOP_STRETCH:0);
        if (!write(GENI_M_CMD0,current)) return false;
        issued=true;
        stretch=op==GENI_OP_WRITE;
        return true;
    }
    bool status(unsigned &v) {
        if (!read(GENI_M_IRQ_STATUS,v)) return false;
        if (v&KnownErrors) return fail(R::BusError);
        if (v&~Normal) return fail(R::Unexpected);
        return true;
    }
    bool complete(unsigned flags) {
        unsigned st=0;
        if (!read(GENI_STATUS,st) || (st&(GENI_M_CMD_ACTIVE|Secondary))) return fail(R::Unexpected);
        issued=false;
        return write(GENI_M_IRQ_CLEAR,flags);
    }
    bool sendIndex(unsigned addr,unsigned reg,unsigned n,uint64_t begin) {
        if (!write(GENI_TX_LEN,n) || !inTime(begin) || !startCommand(GENI_OP_WRITE,addr) ||
            !write(GENI_TX_WATERMARK,1)) return false;
        bool sent=false;
        for (unsigned i=0;i<512 && inTime(begin);++i) {
            unsigned flags=0;
            if (!status(flags)) return false;
            if (flags&Rx) return fail(R::Unexpected);
            if (!sent && (flags&(Done|TxNotEmpty))) return fail(R::Unexpected);
            if (flags&Tx) {
                if (sent || !at(GENI_TX_FIFO_STATUS,0)) return fail(R::Unexpected);
                const unsigned data=n==1?reg:((reg>>8)|((reg&255)<<8));
                if (!inTime(begin) || !write(GENI_TX_FIFO,data) ||
                    !write(GENI_TX_WATERMARK,0) || !write(GENI_M_IRQ_CLEAR,Tx)) return false;
                sent=true;
            } else if (flags&Done) {
                if (flags!=Done || !complete(flags) || !idle(false)) return fail(R::Unexpected);
                return true;
            }
            io.waitUs(5);
        }
        return fail(R::Timeout);
    }
    bool receive(unsigned addr,unsigned n,uint8_t *bytes,uint64_t begin) {
        if (!inTime(begin) || !write(GENI_RX_LEN,n) ||
            !inTime(begin) || !startCommand(GENI_OP_READ,addr)) return false;
        for (unsigned i=0;i<512 && inTime(begin);++i) {
            unsigned flags=0;
            if (!status(flags)) return false;
            if (flags&(Tx|TxNotEmpty)) return fail(R::Unexpected);
            if (!(flags&Done)) { io.waitUs(5); continue; }
            // RX_LAST byte-count zero describes a full 32-bit word.
            unsigned state=0,word=0;
            if (!read(GENI_RX_FIFO_STATUS,state)) return false;
            const unsigned length=(state>>28)&7;
            if ((state&0x8fffffffu)!=(LastBit|1u) || (length?length:4u)!=n)
                return fail(R::Invalid);
            if (!read(GENI_RX_FIFO,word) || !at(GENI_RX_FIFO_STATUS,0)) return fail(R::Unexpected);
            // A powered-down bus can return a whole word of ones, even
            // where it would also be a representable signed SAR delta.
            const bool invalid=word==UINT32_MAX;
            unsigned after=0;
            if (!status(after) || !(after&Done) || (after&~(Done|Rx)) ||
                !complete(after) || !idle(true)) return fail(R::Unexpected);
            if (!write(GENI_TX_LEN,0) || !write(GENI_RX_LEN,0) ||
                !at(GENI_TX_LEN,0) || !at(GENI_RX_LEN,0) || !idle(true))
                return fail(R::Unresolved);
            r.retired=true;
            if (!inTime(begin)) return false;
            if (invalid) return fail(R::Invalid);
            for (unsigned k=0;k<n;++k) bytes[k]=uint8_t(word>>(8*k));
            ++r.transfers;
            return true;
        }
        return fail(R::Timeout);
    }
    // No override of the RTL hub's recovery protocol. Vendor RTL cancel
    // may require a separate 0x210 workaround for a held transaction.
    // On SE8 only, request CANCEL on a still active command we issued.
    // Never wait forever or assume an ACK released the bus.
    bool stop(unsigned ctrl,unsigned reply) {
        unsigned st=0,irq=0;
        if (!at(GENI_M_CMD0,current) || !read(GENI_STATUS,st) ||
            (st&(GENI_M_CMD_ACTIVE|Secondary))!=GENI_M_CMD_ACTIVE ||
            !read(GENI_M_IRQ_STATUS,irq) || (irq&~Normal) || (irq&Done)) return false;
        if (!write(GENI_M_CMD_CTRL,ctrl)) return false;
        if (ctrl==GENI_CMD_CTRL_CANCEL) r.cancelled=true; else r.aborted=true;
        for (unsigned i=0;i<100;++i) {
            if (!read(GENI_M_IRQ_STATUS,irq) || (irq&~(reply|Tx|Done))) return false;
            if (irq&reply) {
                if (!read(GENI_STATUS,st) || (st&(GENI_M_CMD_ACTIVE|Secondary))) return false;
                issued=false;
                if (!write(GENI_TX_WATERMARK,0) || !write(GENI_M_IRQ_CLEAR,irq) ||
                    stretch || !idle(true)) return false;
                return write(GENI_TX_LEN,0) && write(GENI_RX_LEN,0) &&
                       at(GENI_TX_LEN,0) && at(GENI_RX_LEN,0) && idle(true);
            }
            io.waitUs(5);
        }
        return false;
    }
    void recover() {
        if (lost || r.retired || !issued || lease.rtl || r.error!=R::Timeout) return;
        if (stop(GENI_CMD_CTRL_CANCEL,GENI_M_CMD_CANCEL)) r.retired=true;
        else if (!lost && r.cancelled && issued && stop(GENI_CMD_CTRL_ABORT,GENI_M_CMD_ABORT)) r.retired=true;
    }
    bool transfer(unsigned addr,unsigned reg,unsigned n,unsigned count,uint8_t *data) {
        if (!clock(start,TotalUs)) return false;
        if (!config()) return fail(R::Config);
        if (!idle(true) || !at(GENI_TX_LEN,0) || !at(GENI_RX_LEN,0)) return fail(R::Busy);
        if (!clock(start,TotalUs)) return false;
        const auto begin=last;
        return sendIndex(addr,reg,n,begin) && receive(addr,count,data,begin);
    }
    bool readShoulder() {
        // The caller has no way to substitute an index or address.
        const auto s=nx_game::sampleShoulder(unsigned(lease.target),lease.device,
            [&](nx_game::Route path,const uint8_t *index,uint8_t *data) {
                unsigned reg=(unsigned(index[0])<<8)|index[1];
                if (!nx_game::match(path,lease.device) || (reg!=0xff00 && reg!=0x1a00 &&
                    reg!=0x1a18 && reg!=0x1a80 && reg!=0x1a84)) { fail(R::Denied); return 0; }
                return transfer(path.address,reg,2,4,data)?4:0;
            });
        switch (s.state) {
            case nx_game::Shoulder::Ok: r.shoulder=s; return true;
            case nx_game::Shoulder::Identity: return fail(R::WrongChip);
            case nx_game::Shoulder::Unconfigured: return fail(R::Unconfigured);
            case nx_game::Shoulder::Changed: return fail(R::Changed);
            case nx_game::Shoulder::Invalid: return fail(R::Invalid);
            default: return false;
        }
    }
    bool readMotor() {
        uint8_t raw[2]{},glb[2]{};
        for (unsigned i=0;i<4;++i) {
            if (i==0 || i==3) {
                if (!transfer(lease.device.address,0x57,1,2,raw)) return false;
                if (raw[0]!=0x92 || raw[1]!=0x70) return fail(R::WrongChip);
            } else if (!transfer(lease.device.address,0x3f,1,1,&glb[i-1])) return false;
        }
        if (glb[0]==255 || glb[1]==255) return fail(R::Invalid);
        if (glb[0]!=glb[1]) return fail(R::Changed);
        r.motorId=0x9270; r.motorState=glb[0];
        return true;
    }
    bool readAmps() {
        uint16_t pair[2]{};
        for (unsigned i=0;i<4;++i) {
            const unsigned k=i<2?i:3-i;
            uint8_t raw[2]{};
            if (!transfer(amp[k].address,3,1,2,raw)) return false;
            if (raw[1]!=0x74) return fail(R::WrongChip);
            const uint16_t v=uint16_t((unsigned(raw[0])<<8)|raw[1]);
            if (i<2) pair[k]=v;
            else if (pair[k]!=v) return fail(R::Changed);
        }
        r.revision[0]=pair[0]; r.revision[1]=pair[1];
        return true;
    }

public:
    explicit Probe(IO &provider):io(provider) {}
    Probe(const Probe &)=delete;
    Probe &operator=(const Probe &)=delete;
    Result run(const Lease &request) {
        if (used || !request.valid()) return {};
        used=true;
        lease=request;
        start=last=io.nowUs();
        r.error=R::None;
        const bool ok=trigger(lease.target)?readShoulder():haptic(lease.target)?readMotor():readAmps();
        if (!ok || !hold() || !clock(start,TotalUs)) {
            if (r.error==R::None) r.error=R::Unresolved;
            recover();
            r.shoulder={}; r.motorId=r.motorState=0; r.revision[0]=r.revision[1]=0;
        }
        return r;
    }
};
} // namespace nx_accessory
