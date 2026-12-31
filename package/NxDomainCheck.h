// SPDX-License-Identifier: BSD-2-Clause-Patent
// A17 adsps.jsn and adspua.jsn. Read a single PDR state on each dedicated
// client, even when service 400 is absent. No FastRPC attach, stream or DSP
// restart. The ADSP worker owns every QRTR packet and closes the listener.
#pragma once
#include "NxSensorDomain.h"

namespace nx_qsh {
struct DomainCheck {
    using Sensor=Notifier<nx_battery::SensorPd,0x5301,false>;
    using Audio=Notifier<nx_battery::AudioPd,0x5302,false>;
    enum Phase : unsigned { Idle, Waiting, Observed, Failed };
    enum Fault : unsigned { None, Route, Time, Interrupted, Reply, Release };
    struct Slot {
        Phase phase=Idle;
        Fault error=None;
        uint32_t state=0;
        uint64_t time=0;
        bool closed=false;
        const char *label(uint64_t now) const {
            if (phase==Idle) return "idle";
            if (phase==Waiting) return "waiting";
            if (phase==Failed || !closed) return "failed";
            if (now<time || now-time>=30000) return "expired";
            using Pd=nx_battery::SensorPd;
            switch(state) {
                case Pd::up: return "up";
                case Pd::down: return "down";
                case Pd::earlyDown: return "early-down";
                case Pd::uninit: return "uninitialized";
                default: return "failed";
            }
        }
    };
    struct View {
        Slot sensor{},audio{};
        bool running() const {return sensor.phase==Waiting || audio.phase==Waiting;}
        bool available(unsigned which) const {
            return !running() && (which==1 ? sensor.phase==Idle : which==2 && audio.phase==Idle);
        }
        void invalidate() {
            for (unsigned i=0;i<2;++i) {
                auto &s=i?audio:sensor;
                if (s.phase==Waiting || s.phase==Observed) s={Failed,Interrupted};
            }
        }
    } view{};
    bool running() const {return view.running();}
    void interrupt() {
        view.invalidate();
        if (sensor.active()) sensor.interrupt();
        if (audio.active()) audio.interrupt();
    }
    static bool owns(uint32_t port) {return port==Sensor::client || port==Audio::client;}
    void receive(uint64_t now,uint32_t local,uint32_t node,uint32_t from,
                 const uint8_t *p,uint32_t n) {
        if (local==Sensor::client) sensor.receive(now,node,from,p,n);
        else if (local==Audio::client) audio.receive(now,node,from,p,n);
    }
    template<class Send>
    void poll(const QcomQrtr *q,uint32_t node,uint32_t port,uint64_t now,
              bool healthy,bool room,unsigned which,Send send) {
        if (!healthy || !q) {
            if (running() || view.sensor.phase==Observed || view.audio.phase==Observed) interrupt();
            return;
        }
        if (running()) {
            if (view.sensor.phase==Waiting) step(sensor,view.sensor,*q,now,room,send);
            else step(audio,view.audio,*q,now,room,send);
        } else if (room && view.available(which)) {
            auto &slot=which==1?view.sensor:view.audio;
            const bool ok=which==1?sensor.begin(*q,node,port,now,send):audio.begin(*q,node,port,now,send);
            slot=ok?Slot{Waiting,None,0,now}:Slot{Failed,Route};
        }
    }
private:
    Sensor sensor{};
    Audio audio{};
    template<class Domain,class Send>
    static void step(Domain &owner,Slot &slot,const QcomQrtr &q,uint64_t now,bool room,Send send) {
        using Pd=nx_battery::SensorPd;
        Fault error=None;
        uint32_t result=0;
        if (!room) error=Interrupted;
        else if (now<slot.time || now-slot.time>=Pd::responseMs) error=Time;
        else {
            const auto state=owner.step(q,now,true,send);
            result=owner.observation();
            if (state==Domain::Lost) error=Reply;
            else if (!result) return;
            else if ((result==Pd::up)!=(state==Domain::Up) ||
                     (result!=Pd::up && result!=Pd::down && result!=Pd::earlyDown &&
                      result!=Pd::uninit)) error=Reply;
        }
        const bool closed=owner.end(q,send);
        if (!closed && error==None) error=Release;
        slot={error==None?Observed:Failed,error,error==None?result:0,now,closed};
    }
};
} // namespace nx_qsh
