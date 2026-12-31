// SPDX-License-Identifier: BSD-2-Clause-Patent
// Use the independently clocked xHC model, with the actual transport and
// session. The adapter is a separate translation unit, as in the kernel.
#include "MockHid.h"
#include "NxUsbHid.h"
#define main nx_hid_transfer_test
#include "nx729j_hid_transfer.cpp"
#undef main

void injectReportFailure(unsigned count);
enum class Exit { Stop, Unplug, InvalidLease, Revoked, Delivery, Reentrant };

static void run(IOService &provider,Exit reason) {
    Model hw;
    nx_usb_hid::Sink sink;
    Transport<Model> tx(hw,hw.mem,hw.caps);
    Session<Transport<Model>,nx_usb_hid::Sink> session(tx,sink);
    const auto initial=liveObjects,terminated=terminatedServices;
    const auto gen=Model::generation;
    hw.attach(1,Keyboard|Mouse,Full);
    assert(tx.begin(gen,1,1,8,hw.command.position,hw.produced,hw.slot[1].ep0.position,hw.nports));
    assert(session.start(gen,1,1,config(),hub(hw.nports)));
    for (unsigned ms=0;ms<=220;ms+=10) assert(session.poll(ms));
    assert(session.count()==2 && liveObjects>initial);
    reports.clear();reportSenders.clear();
    hw.report(1,0x81,8,2,0,4);
    hw.report(1,0x82,3,1,0xf9,4);
    for (unsigned ms=221;ms<=223;++ms) assert(session.poll(ms));
    assert(reports.size()==2 && reports[0]==std::vector<uint8_t>({2,0,4,0,0,0,0,0}) &&
           reports[1]==std::vector<uint8_t>({1,0xf9,4}));
    assert(reportSenders[0]!=reportSenders[1]);
    for (auto *d:reportSenders)
        assert(d->registered && !d->terminated && d->getProvider()==&provider);
    const unsigned before=hw.writes;
    switch (reason) {
        case Exit::Stop: session.stop();break;
        case Exit::Unplug:
            hw.unplug(1);
            assert(session.poll(400) && !session.count() && hw.closes==1);
            break;
        case Exit::InvalidLease:
            hw.held=false;
            assert(!session.poll(224) && hw.writes==before);
            break;
        case Exit::Revoked:
            sink.revoke(gen);
            assert(liveObjects==initial);
            break;
        case Exit::Delivery:
            // Ambiguous new key and failed immediate release. The session
            // must still send an all-up before removing both interfaces.
            injectReportFailure(2);
            hw.report(1,0x81,8,2,0,5);
            assert(!session.poll(224));
            break;
        case Exit::Reentrant:
            reportCallback=[&]() { sink.revoke(gen); };
            hw.report(1,0x81,8,1,0,6);
            assert(!session.poll(224));
            reportCallback=nullptr;
            break;
    }
    session.stop();sink.revoke(gen);
    const auto n=reports.size();
    session.stop();sink.revoke(gen);
    assert(!session.count() && !session.running() && liveObjects==initial &&
           terminatedServices==terminated+2 && reports.size()==n);
    // Detach order can vary during nested cancellation. Every sender must
    // end on an empty report. No report after the last release may stick.
    for (unsigned i=0;i<2;++i) {
        unsigned last=i;
        for (unsigned j=2;j<n;++j) if (reportSenders[j]==reportSenders[i]) last=j;
        assert(last>i && reports[last]==std::vector<uint8_t>(i?3:8,0));
    }
}
int main() {
    IOService provider;
    nx_usb_hid_ready(&provider);
    for (auto reason:{Exit::Stop,Exit::Unplug,Exit::InvalidLease,Exit::Revoked,
                      Exit::Delivery,Exit::Reentrant}) run(provider,reason);
    assert(liveObjects==1 && provider.holds==1);
}
