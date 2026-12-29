// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <string.h>
#include "../package/NxAltNotify.h"

using Pan = nx_alt::Subscription;
static const uint8_t ok[16] = {0x0c,0x80,0,0,1,0,0,0,0x15};
static auto unsent = [](const uint8_t *, unsigned) {assert(false); return -1;};
struct Sender {
    unsigned command;
    int result;
    int operator()(const uint8_t *packet, unsigned n) const {
        uint8_t expected[24]={0x0c,0x80,0,0,1,0,0,0,0x15};
        expected[12] = uint8_t(command);
        assert(n==24 && !memcmp(packet,expected,n));
        return result;
    }
};
int main() {
    Pan passive;
    passive.observed(1);
    passive.tick(1,unsent);
    assert(!passive.view.notices && passive.start(2) && !passive.start(3));
    passive.tick(3,Sender{16,-1});
    passive.observed(4);
    assert(!passive.view.notices && !passive.view.waiting);
    passive.tick(5,Sender{16,0});
    passive.tick(6,unsent);
    assert(!passive.response(nullptr,16,6));
    assert(passive.response(ok,12,6));
    for(unsigned i=0;i<25;++i) {
        passive.observed(10+i);
        passive.tick(10+i,Sender{17,-1});
        passive.tick(10+i,Sender{17,0});
        passive.tick(10+i,unsent);
        assert(passive.response(ok,16,10+i));
        assert(passive.view.confirmed==i+1 && passive.view.state==Pan::Listening);
        passive.tick(10+i,unsent);
    }
    for(unsigned i=0;i<=Pan::capacity;++i) passive.observed(99);
    assert(passive.view.error==Pan::Overflow && !passive.start(101));
    passive.tick(102,unsent);
    for(unsigned n=0;n<=24;++n) {
        Pan p;
        assert(p.start(1));
        p.tick(1,Sender{16,0});
        uint8_t reply[24]={};
        memcpy(reply,ok,sizeof ok);
        assert(p.response(reply,n,2)==(n>=12));
        p.tick(5001,unsent);
        assert(p.view.error==(n<12 ? Pan::Deadline : n==12 || n==16 ? Pan::None : Pan::Reply));
    }
    for(unsigned i=0;i<5;++i) {
        Pan p;
        assert(p.start(1));
        p.tick(1,Sender{16,0});
        assert(p.response(ok,12,2));
        p.observed(30000);
        p.tick(30001,Sender{17,i==0 ? -2 : i==1 ? -1 : 0});
        if(i==2) p.disconnect();
        if(i==3) p.tick(29999,unsent);
        if(i==4) assert(p.response(ok,16,35000));
        p.tick(35002,unsent);
        assert(p.view.state==Pan::Failed && !p.view.confirmed &&
               p.view.error==(i==0 ? Pan::Send : i==2 ? Pan::Link : Pan::Deadline));
        assert(p.response(ok,16,35003) && !p.active());
    }
}
