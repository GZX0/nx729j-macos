// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in powered::Machine. Reuse exactly the original USB2 owner.
// No new maps, no port power, no PHY changes, no role reassignment.
    unsigned resumeMode() const {
        return dataOnly ? nx_hid_watch::Quiet : assigned ? nx_hid_watch::Screen :
            sourcePort ? nx_hid_watch::Source : nx_hid_watch::Dock;
    }
    // Called with the snapshot lock at the end of an exclusive worker.
    void offerResume(unsigned outcome) {
        const auto &r=report;
        const bool stopped=outcome==Enumerated && !r.unresolved && !r.inputError &&
            (!watching || (cancelled && (stopReason==nx_hid_watch::Cancel || stopReason==nx_hid_watch::Idle)));
        const bool detached=outcome==Stopped && watching && !cancelled &&
            r.hstep==unsigned(xhci::Step::Input) && r.result==unsigned(xhci::Result::Changed);
        if ((!stopped && !detached) || !host || !hidTrial || auditOnly || computer || cold ||
            super || outlets || auxOnly || !owner || !mapped || !op || !r.halted ||
            !r.hid || r.error || !r.attemptedDma || r.dma!=2 || !r.pinned || r.page ||
            r.rails!=2 || r.trace.issued || r.trace.raised || r.generation!=gen ||
            !gen || !pair || domain.config().generation!=gen || !domain.retained()) return;
        replug.owner=this;
        replug.original=pair;
        replug.base=gen;
        replug.mode=resumeMode();
        replug.changed=detached;
        replug.native=systemInput;
        replug.stage=detached?"disconnected":"parked";
    }
    // No register in the xHC window is touched until the powered host,
    // independent clock and original lease have all been re-established.
    bool resumeCore() {
        if (!resuming || !host || !domain.ready() || !warm() || !clocks() ||
            !report.displayClock.independent() || !connector.valid ||
            pin11()!=int((connector.misc>>1)&1)) return false;
        auto *g=pages[Global].va;
        auto *q=pages[Scratch].va;
        return g[0x120/4]==0x33313130 && g[0x140/4]==0x4020400a &&
            (g[0x110/4]&0x3800)==0x1000 && (g[0x118/4]&0x33)==1 &&
            !(g[0x200/4]&0x80020150) && q[0x808/4]==13 &&
            !q[0x810/4] && !q[0x830/4] && held(this);
    }
    bool loadHalted(unsigned offset,uint32_t &word) {
        // No xHC register other than USBCMD and USBSTS is read during
        // HCRST. resumeCore uses only the separate DWC3 wrapper and GCC.
        return xhci::region(offset,4) && resumeCore() && readPhysical(core+offset,word);
    }
    bool resumeLease() {
        if (!line() || !resumeCore() || !halted(this) ||
            temperature()!=nx_hid_watch::Ok || !domain.lockStream()) return false;
        const bool ok=domain.verifyMapped(domain,domain.reservation(),domain.window(),domain.config());
        domain.unlockStream();
        return ok && line() && resumeCore() && halted(this);
    }
    bool resetHalted(unsigned offset) {
        if (offset!=op || resetting || !resuming || !replug.start ||
            !resumeCore() || !halted(this) || !line()) return false;
        resetting=true;
        const bool issued=writeHost(core+op,2);
        resetting=false;
        return issued;
    }
    bool resumeTicket(const ReplugRecord &prior,bool install) {
        return prior.native==systemInput && (!systemInput || nx_native_drained(prior.base)) &&
            resumeCore() && nx_hid_replug_arm(prior.base,prior.mode,gen,pair,prior.changed,install);
    }
    bool prepareResume(const ReplugRecord &prior,ReplugProof &frame,xhci::replug::Result &result) {
        // The prior worker has ended. Its RAM, stream, controller and
        // mappings survive, never its policy, witness or clock deadline.
        if (this!=prior.owner || !owner || !host || !mapped || !hidTrial || auxOnly || outlets ||
            prior.native!=systemInput || (systemInput && (sourcePort || !nx_native_drained(prior.base))) ||
            !prior.base || !domain.ready() || domain.config().generation!=prior.base ||
            prior.gen<=prior.base || prior.pair<=prior.original || resumeMode()!=prior.mode) return false;
        resuming=true;
        gen=prior.gen; pair=prior.pair;
        verified=checked=hostSince=vacant=0;
        thermal={}; connector={}; resumeTune={};
        invalid=watching=cancelled=powered=false;
        stopReason=nx_hid_watch::Cancel;
        report={};
        report.step="recheck";
        report.generation=gen;
        report.pair=pair;
        report.hid=report.pinned=report.attemptedDma=true;
        report.dma=domain.status();
        if (screen) report.display="unknown";
        if (sourcePort) report.otg="unknown";
        since=nowMs();
        if (temperature()!=nx_hid_watch::Ok || !active() || !rails()) return false;
        powered=true;
        if (!dock()) return false;
        // A first handoff may have selected UTMI itself. In that case
        // the PIPE branch is still on (7). Never accept a new parent.
        report.displayClock.choice=history.displayClock.choice?history.displayClock.choice:7;
        if (!resumeTicket(prior,false) || !dock() || !resumeCore()) return false;
        frame.link=report.link; frame.gen=gen; frame.pair=pair;
        frame.misc=connector.misc; frame.sm=connector.sm; frame.src=connector.src;
        frame.sink=connector.sink; frame.tune=resumeTune; frame.word=report.status;
        frame.changes=report.indications; frame.choice=report.displayClock.choice;
        if (frame.word!=history.status || frame.changes<history.indications ||
            (prior.changed && frame.changes==history.indications)) return false;
        xhci::replug::ResetHost reset(*this,result,op);
        if (!prior.start) return reset.check(frame.ring,prior.changed) && resumeTicket(prior,false);
        frame.ring=prior.proof.ring; // run() takes its own two new register snapshots
        return frame.follows(prior.proof,nowMs(),screen) &&
               reset.run(prior.proof.ring,prior.changed);
    }
    static void resumeWorker(void *p,wait_result_t) {
        thread_set_thread_name(current_thread(),"nx_host");
        __atomic_store_n(&state,Running,__ATOMIC_RELEASE);
        auto &s=*static_cast<Machine *>(p);
        const auto prior=replug;
        ReplugProof proof{};
        xhci::replug::Result result{};
        bool pass=s.prepareResume(prior,proof,result);
        const bool attempted=result.attempts!=0;
        unsigned done=prior.changed ? Stopped : Enumerated;
        if (attempted) {
            done=Retained;
            s.report.step="reset";
            s.report.writes=result.attempts;
            if (pass && s.dock() && s.resumeTicket(prior,false) &&
                s.domain.advance(&s,prior.base,prior.gen) && s.resumeLease() &&
                s.resumeTicket(prior,true)) {
                s.report.phy=hostphy::Ready;
                s.report.repeater=nx_eusb2::Ready;
                while (!take()) IOSleep(1);
                replug.reset=result;
                replug.checked=false;
                replug.count=prior.count+1;
                replug.stage="running";
                drop();
                done=s.runHub();
                if (!s.watching && done==Enumerated) done=Stopped;
                nx_hid_watch_end(s.gen,s.watching && s.cancelled && done==Enumerated,s.stopReason);
            }
            s.report.dma=s.domain.status();
        } else if (!s.domain.ready()) {
            done=Retained;
            pass=false;
        }
        while (!take()) IOSleep(1);
        replug.busy=false;
        replug.reset=result;
        replug.checked=pass && !prior.start;
        replug.proof=replug.checked?proof:ReplugProof{};
        replug.stage=replug.checked?"checked":"rejected";
        if (attempted || done==Retained) {
            history=s.report;
            requested=s.gen;
            replug.owner=nullptr;
            replug.count=prior.count+unsigned(attempted);
            replug.stage=done==Retained?"retained":"closed";
            s.offerResume(done);
        } else requested=prior.base;
        auditing=0;
        __atomic_store_n(&state,done,__ATOMIC_RELEASE);
        drop();
        thread_terminate(current_thread());
    }
