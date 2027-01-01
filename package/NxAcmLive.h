// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J USB-A peripheral. The online owner shares the same exclusive
// worker, SID and boot-lifetime retention rules as the host controller.
// This contract cannot vote on a rail, write a register or switch roles.
#pragma once
#include "NxNcm.h"
#include "NxUsbDualSession.h"

namespace nx_usb::pc {
struct Frame {
    Report core{};
    Wire wire{};
    dual_detail::Sample idle{};
    FifoStatus fifo=FifoStatus::Snapshot;
    bool valid=false;

    template<class Read> bool capture(Read read) {
        valid=false;
        core=sample(read);
        wire=inspect(core,read);
        fifo=auditFifos(core,wire);
        return valid=(fifo==FifoStatus::Ok && wire.general==4 && wire.hs==0x10000000 &&
            !wire.ss && idle.take(read,0,true,true) && idle.gsts==wire.gsts &&
            idle.ctl==core.ctl && idle.dev==core.dev);
    }
    bool silicon(const Frame &b) const {
        return valid && b.valid && core.id==b.core.id && core.cap==b.core.cap &&
            core.hw==b.core.hw && wire.hw1==b.wire.hw1 &&
            wire.hw6==b.wire.hw6 && wire.hw7==b.wire.hw7;
    }
    bool same(const Frame &b) const {
        // DSTS.SOFFN can move even on consecutive halted snapshots.
        return silicon(b) && idle.sameCore(b.idle) && wire.tx0==b.wire.tx0 &&
            wire.tx1==b.wire.tx1 && wire.tx2==b.wire.tx2 && wire.rx==b.wire.rx;
    }
};

enum Stage : unsigned { Empty, Mappings, Handoff, Tables, Reset, Layout, Session, Run, Ready, Halt, Restored };
enum Failure : unsigned { None, Owner, Health, Domain, Port, Gadget, WaitHost, WaitClient, Node };
struct Activity {
    Stage stage=Empty;
    Failure error=None;
    unsigned connects=0,resets=0,events=0,setups=0,speed=255;
    unsigned writes=0,scratch=0,polls=0;
    bool configured=false,dtr=false,open=false,node=false,halted=false;
    bool network=false;
    ncm::View net{};
    unsigned inBlocks=0,outBlocks=0,badBlocks=0,notifications=0;
};
struct Backend {
    void *context;
    unsigned misc;
    Frame witness;
    dma::Window window;
    dma::Config config;
    // local only checks the original owner's mappings and clock/role lease.
    // verify brackets the private translation walk with the SMMU lock.
    // monitor may call the ADSP and PMIC, never with that lock held.
    bool (*local)(void *,dma::Window,const dma::Config &);
    bool (*verify)(void *,dma::Window,const dma::Config &,bool streaming);
    bool (*monitor)(void *);
    void (*update)(void *,const Activity &);
    bool network=false;
    bool valid() const {
        return context && (misc==0xa9 || misc==0xab) && witness.valid &&
            window.data && window.tables && window.bytes==dma::kBytes && window.tableBytes==dma::kTableBytes &&
            !((uintptr_t(window.data)|uintptr_t(window.tables))&0x3fff) &&
            config.generation>=3 && config.generation<UINT32_MAX &&
            config.sid==dma::kSid && config.iova==dma::kIova && config.bytes==dma::kBytes &&
            config.tcr==0x80a03020 && config.tcr2==0x38001 && config.mair==0xff44 &&
            config.sctlr==0xc01027 && (config.cbar&~255u)==0x1f300 && (config.cbar&255) &&
            config.cba2r==1 && local && verify && monitor && update;
    }
};
// Invoke synchronously on the exclusive board worker. The callbacks,
// node and all backing memory must remain valid until reset.
extern "C" bool nx_pc_run(const Backend *,Activity *);
} // namespace nx_usb::pc
