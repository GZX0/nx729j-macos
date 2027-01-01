// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once by ThermalProbe.cpp. Only an explicit root request opens
// windows. The optional game binding retains two read-only pad mappings.
#pragma once
#include "ThermalProbe.h"
#include "NxFanSense.h"
#include "NxGameSwitch.h"
#include "NxEpss.h"
#include "NxAccessoryPads.h"
#include "NxDpSwitch.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

#include "NxBeforeClaim.h"
namespace nx_tsens {
// 7/7 NX729J vendor DTBs. The three banks expose 16/16/9 named
// thermal zones. Only read valid status registers for enabled sensors.
// No trip, interrupt, calibration or DSP/ISP access is needed.
constexpr unsigned slots[] = {16, 16, 9};
constexpr unsigned wanted[] = {(1u<<slots[0])-1, (1u<<slots[1])-1, (1u<<slots[2])-1};
static_assert(THERMAL_CONTROLLERS == 3 && THERMAL_SENSORS == 16, "unexpected TSENS layout");
static_assert(THERMAL_TM_STATUS + 4u*THERMAL_SENSORS <= 0x100, "TM status outside window");

static bool profile() {
    struct Setting { const char *key; char digit; };
    constexpr Setting required[] = {
        {"buttons",'2'}, {"nx-touch",'2'}, {"nx-panel",'4'}, {"wifi",'5'},
        {"nx-dma",'1'}, {"nx-wcn-power",'1'}, {"native-ufs-root",'1'},
        {"thermal",'0'}, {"thermal-level",'0'}, {"cpufreq",'0'},
        {"cpufreq-boost",'0'}, {"board-clock",'0'}, {"platform-sleep",'0'},
        {"dpu-scanout",'0'}, {"memory-outside",'0'}, {"usb",'0'}, {"cam",'0'}
    };
    for (const auto &arg : required) {
        char text[3] = {};
        if (!PE_parse_boot_arg_str(arg.key, text, sizeof text) ||
            text[0] != arg.digit || text[1]) return false;
    }
    return true;
}

struct Region {
    IOMemoryMap *mapping = nullptr;
    const volatile uint32_t *base = nullptr;
    Region() = default;
    Region(const Region &) = delete;
    Region &operator=(const Region &) = delete;
    ~Region() { if (mapping) mapping->release(); }
    bool open(uint64_t pa,unsigned bytes=0x100) {
        // TSENS and pad windows use 0x100 bytes. The three EPSS windows
        // extend to the last possible per-CPU request. IOKit preserves
        // the offset within a 16 KiB page.
        if (bytes!=0x100 && (bytes!=nx_epss::span || pa<nx_epss::start ||
            pa>nx_epss::start+0x2000 || (pa&0xfff))) return false;
        IODeviceMemory *mem = IODeviceMemory::withRange(pa, bytes);
        if (!mem) return false;
        mapping = mem->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
        mem->release();
        if (!mapping || mapping->getLength() < bytes) return false;
        base = reinterpret_cast<const volatile uint32_t *>(mapping->getVirtualAddress());
        return base && !(reinterpret_cast<uintptr_t>(base) & 3u);
    }
    uint32_t read(unsigned off) const { return base[off / 4]; }
};

struct Snapshot {
    unsigned mapped = 0, ready = 0;
    unsigned version[3] = {}, enabled[3] = {}, valid[3] = {}, alarm[3] = {};
    int16_t zone[THERMAL_CONTROLLERS][THERMAL_SENSORS]{};
    int32_t hottest[THERMAL_GROUPS];
    int32_t ddr = THERMAL_NONE, cpu0 = THERMAL_NONE;
    Snapshot() { for (auto &v : hottest) v = THERMAL_NONE; }

    template<class Window>
    void sample(unsigned c) {
        Window srot, tm;
        if (!srot.open(thermal_srot_base[c])) return;
        mapped |= 1u << c;
        version[c] = srot.read(THERMAL_SROT_VERSION);
        if ((version[c] >> 28) != 2u) return;
        const uint32_t ctrl = srot.read(THERMAL_SROT_CTRL);
        if (ctrl == ~0u || !(ctrl & THERMAL_CTRL_ENABLE)) return;
        enabled[c] = (ctrl >> THERMAL_CTRL_SENSOR_SHIFT) & wanted[c];
        if (!enabled[c] || !tm.open(thermal_tm_base[c])) return;
        int32_t values[THERMAL_SENSORS];
        unsigned seen = 0, flags = 0;
        for (unsigned s = 0; s < slots[c]; ++s) {
            if (!(enabled[c] & (1u << s))) continue;
            for (unsigned n = 0; n < THERMAL_READ_TRIES; ++n) {
                const uint32_t word = tm.read(THERMAL_TM_STATUS + 4u * s);
                // Retry only a conversion whose VALID bit is still clear.
                // A floating bus can look like a valid -0.1 C. Do not let
                // a later cool read conceal a bus fault or VALID overrange.
                if (word == ~0u) break;
                if (!(word & THERMAL_STATUS_VALID)) continue;
                const int32_t dC = thermal_status_mc(word) / 100;
                if (dC < -400 || dC > 1500) break;
                values[s] = dC;
                seen |= 1u << s;
                if ((word >> THERMAL_STATUS_FLAGS_SHIFT) & 0x1cu) flags |= 1u << s;
                break;
            }
        }
        // Discard a whole controller if the firmware changed its state.
        if (srot.read(THERMAL_SROT_CTRL) != ctrl ||
            srot.read(THERMAL_SROT_VERSION) != version[c]) return;
        ready |= 1u << c;
        valid[c] = seen;
        alarm[c] = flags;
        for (unsigned s = 0; s < slots[c]; ++s) {
            if (!(seen & (1u << s))) continue;
            zone[c][s] = int16_t(values[s]);
            auto &peak = hottest[thermal_group_of[c][s]];
            if (values[s] > peak) peak = values[s];
            if (c == 1 && s == 1) cpu0 = values[s];
            if (c == 1 && s == 9) ddr = values[s];
        }
    }

    int report(char *text, unsigned size) const {
        if (!(valid[0] | valid[1] | valid[2])) return -EIO;
        bool complete = true;
        int32_t cpu = THERMAL_NONE;
        for (unsigned i = 0; i < 3; ++i) {
            if (valid[i] != wanted[i]) complete = false;
            if (hottest[i] > cpu) cpu = hottest[i];
        }
        const int32_t nums[] = {cpu, hottest[THERMAL_GROUP_GPU], hottest[0], hottest[1], hottest[2], ddr, cpu0};
        char field[7][8];
        for (unsigned i = 0; i < 7; ++i) {
            if (nums[i] == THERMAL_NONE) snprintf(field[i], sizeof field[i], "na");
            else snprintf(field[i], sizeof field[i], "%d", nums[i]);
        }
        const auto band = nx_fan::Curve::preview(cpu0);
        char range[4] = "na";
        if (band.low >= 0) {
            range[0] = char('0' + band.low);
            range[1] = '/';
            range[2] = char('0' + band.high);
        }
        const int n = snprintf(text, size,
            "TSENS st=%s units=dC cpu=%s gpu=%s cpu0_2=%s cpu3_6=%s cpu7=%s ddr=%s "
            "mapped=%x ready=%x valid=%x/%x/%x enabled=%x/%x/%x alarm=%x/%x/%x v=%x/%x/%x "
            "cpu0=%s fan_curve=%s applied=0",
            complete ? "ok" : "partial", field[0], field[1], field[2], field[3], field[4], field[5],
            mapped, ready, valid[0], valid[1], valid[2], enabled[0], enabled[1], enabled[2],
            alarm[0], alarm[1], alarm[2], version[0], version[1], version[2], field[6], range);
        // Preserve hardware slot order and missing entries. Recompute
        // all published group peaks independently in the SSH reader.
        if (n <= 0 || unsigned(n) >= size) { text[0]=0; return -EOVERFLOW; }
        unsigned at=unsigned(n);
        for (unsigned c=0;c<THERMAL_CONTROLLERS;++c) {
            for (unsigned s=0;s<slots[c];++s) {
                const char *before=s ? "," : c ? "/" : " zones=";
                const int bytes=(valid[c]&(1u<<s))
                    ? snprintf(text+at,size-at,"%s%d",before,int(zone[c][s]))
                    : snprintf(text+at,size-at,"%sna",before);
                if (bytes<=0 || unsigned(bytes)>=size-at) { text[0]=0; return -EOVERFLOW; }
                at+=unsigned(bytes);
            }
        }
        return int(at);
    }
};
} // namespace nx_tsens

#ifdef KERNEL
extern "C" void nx_fan_lpg(nx_fan::Lpg *) __attribute__((weak_import));
extern "C" int nx_fan_lpg_observe(nx_fan::Lpg *,bool (*)(void)) __attribute__((weak_import));
extern "C" int nx_adc_observe(char *, unsigned, bool (*)(void)) __attribute__((weak_import));
extern "C" int nx_bcl_observe(char *, unsigned, bool (*)(void)) __attribute__((weak_import));
extern "C" int nx_supply_observe(char *, unsigned, bool (*)(void)) __attribute__((weak_import));
extern "C" int nx_alarm_observe(char *, unsigned, bool (*)(void)) __attribute__((weak_import));
#elif defined(NX_BEFORE_CLAIM_TEST)
extern "C" int nx_fan_lpg_observe(nx_fan::Lpg *,bool (*)(void));
#endif
// Only an explicit root request can observe GPIO174. Do not join the
// periodic temperature reader, toggle pinmux or claim the shared TLMM IRQ.
extern "C" int nx_fan_status(char *text, unsigned size) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    if (!nx_tsens::profile()) return -ENOTSUP;
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
#if defined(KERNEL) || defined(NX_BEFORE_CLAIM_TEST)
    // A rejected lease leaves the usual GPIO-only observation available.
    // On the staged profile the legacy nx_fan_lpg refuses all SPMI access.
    const int leased=nx_before_claim::run(text,size,[](char *s,unsigned cap,nx_before_claim::Ready ready) {
#ifdef KERNEL
        if (!nx_fan_lpg_observe) return -ENOTSUP;
#endif
        return nx_fan::observe<nx_tsens::Region>(s,cap,ready,nx_fan_lpg_observe);
    });
    if (leased!=-ENOTSUP && leased!=-EBUSY) return leased;
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
#endif
    const auto pin = nx_fan::sample<nx_tsens::Region>();
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
    nx_fan::Lpg lpg{};
#ifdef KERNEL
    if (pin.state != nx_fan::State::Invalid && nx_fan_lpg) nx_fan_lpg(&lpg);
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
#endif
    return pin.report(text, size, {}, lpg);
}

// Called on demand from thread context, never from the thermal sampler.
extern "C" int nx_game_status(char *text, unsigned size) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    if (!nx_tsens::profile()) return -ENOTSUP;
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
    const auto pins = nx_game::sample<nx_tsens::Region>([](unsigned ms) {
        IOSleep(ms);
        return !native_thermal_info[0] && !readSleeping();
    });
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
    return pins.report(text, size);
}

// No timer, polling thread, IRQ or PMIC transaction of our own. The
// existing key poller visits the mapped pads only on opt-in. The short
// try-lock also protects against teardown during IOHID delivery. Never
// wait for the control thread while processing the physical power key.
namespace nx_tsens {
struct GameBinding {
    struct Pad {
        IOMemoryMap *map=nullptr;
        const volatile uint32_t *base=nullptr;
        uint32_t read(unsigned off) const {return base[off/4];}
        bool bind(uint64_t pa) {
            Region r;
            if (!r.open(pa)) return false;
            map=r.mapping; base=r.base; r.mapping=nullptr;
            return true;
        }
        void close() {
            if (map) map->release();
            *this={};
        }
    } a{},b{};
    unsigned busy=0, enabled=0;
    nx_game::Snapshot original{};
    nx_game::Edges edges{};
    bool take() {return !__atomic_exchange_n(&busy,1u,__ATOMIC_ACQUIRE);}
    void drop() {__atomic_store_n(&busy,0u,__ATOMIC_RELEASE);}
    bool active() const {return __atomic_load_n(&enabled,__ATOMIC_ACQUIRE)!=0;}
    void stop() {
        __atomic_store_n(&enabled,0u,__ATOMIC_RELEASE);
        a.close(); b.close(); original={}; edges={};
    }
    int start() {
        using namespace nx_game;
        if (!profile()) return -ENOTSUP;
        if (native_thermal_info[0] || readSleeping()) return -EBUSY;
        if (!a.bind(address17) || !b.bind(address85)) return -EIO;
        if (native_thermal_info[0] || readSleeping()) return -EBUSY;
        original=contacts(a,b);
        if (original.state!=State::Ok || native_thermal_info[0] || readSleeping()) return -EBUSY;
        __atomic_store_n(&enabled,1u,__ATOMIC_RELEASE);
        return 0;
    }
    void tick(uint64_t now,bool allowed,int (*send)(unsigned)) {
        if (!allowed || !send || native_thermal_info[0] || readSleeping()) {edges={};return;}
        const auto p=nx_game::contacts(a,b);
        if (p.cfg17!=original.cfg17 || p.cfg85!=original.cfg85 ||
            p.state==nx_game::State::Invalid || p.state==nx_game::State::Config) {
            stop(); return;
        }
        if (native_thermal_info[0] || readSleeping()) {edges={};return;}
        const unsigned edge=edges.next(p,now);
        // Never repeat a failed key-down. Release recovery is owned by IOHID.
        if (edge && send(edge)) stop();
    }
};
static GameBinding game{};
}
extern "C" int nx_game_enable(int value) {
    auto &g=nx_tsens::game;
    if (value==-1) return g.active();
    if (value!=0 && value!=1) return -EINVAL;
    if (!g.take()) return -EBUSY;
    int rc=0;
    if (!value) g.stop();
    else if (!g.active() && (rc=g.start())!=0) g.stop();
    g.drop();
    return rc;
}
extern "C" void nx_game_tick(uint64_t now,bool allowed,int (*send)(unsigned)) {
    auto &g=nx_tsens::game;
    if (!g.active() || !g.take()) return;
    if (g.active()) g.tick(now,allowed,send);
    g.drop();
}

// Separate manual snapshot. A game switch or temperature query cannot
// sample accessory pins, and no user-space read starts a bus transaction.
extern "C" int nx_accessory_status(char *text, unsigned size) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    if (!nx_tsens::profile()) return -ENOTSUP;
    return nx_game::accessoryStatus<nx_tsens::Region>(text,size,[]() {
        return native_thermal_info[0] || readSleeping();
    });
}

// The active audio/DSP profiles may change shared pins, clocks or ADC usage.
namespace nx_tsens {
static bool passiveProfile() {
    char dsp[3] = {}, audio[3] = {};
    return profile() &&
           PE_parse_boot_arg_str("adsp", dsp, sizeof dsp) && dsp[0]=='0' && !dsp[1] &&
           PE_parse_boot_arg_str("audio", audio, sizeof audio) && audio[0]=='0' && !audio[1];
}
using Observer = int (*)(char *,unsigned,bool (*)(void));
static int monitorStatus(char *text,unsigned size,Observer observe) {
    if (!text || size < 2) return -EINVAL;
    text[0]=0;
    if (!observe) return -ENOTSUP;
    if (!passiveProfile()) {
        if (!profile()) return -ENOTSUP;
        return nx_before_claim::run(text,size,observe);
    }
    auto available=[]() { return !native_thermal_info[0] && !readSleeping(); };
    if (!available()) return -EBUSY;
    const int rc=observe(text,size,available);
    if (!available()) { text[0]=0; return -EBUSY; }
    return rc;
}
} // namespace nx_tsens

// Power-source updates are mutually exclusive with a DSP battery owner.
// The static boot profile is checked before mapping any SPMI windows.
extern "C" bool nx_ac_profile(void) { return nx_tsens::passiveProfile(); }
extern "C" bool nx_ac_awake(void) { return !native_thermal_info[0] && !readSleeping(); }

// Same NX-only profile as the TSENS reader, including cpufreq=0.
// A control write requests one snapshot, never an OPP or CPU mask.
extern "C" int nx_epss_status(char *text,unsigned size) {
    if (!text || size<2) return -EINVAL;
    *text=0;
    if (!nx_tsens::profile()) return -ENOTSUP;
    nx_epss::Domain cpu[3]{};
    nx_tsens::Snapshot heat;
    for (unsigned c=0;c<3;++c) {
        if (!nx_ac_awake()) return -EBUSY;
        heat.sample<nx_tsens::Region>(c);
        if (!nx_ac_awake()) return -EBUSY;
        if (heat.valid[c]!=nx_tsens::wanted[c]) return -EIO;
    }
    unsigned captured=0;
    for (unsigned d=0;d<3;++d) {
        if (!nx_ac_awake()) return -EBUSY;
        nx_tsens::Region r;
        if (!r.open(nx_epss::start+0x1000u*d,nx_epss::span)) continue;
        bool lost=false;
        cpu[d]=nx_epss::inspect(d,[&](unsigned offset,uint32_t &value) {
            if (!nx_ac_awake()) {lost=true;return false;}
            value=r.read(offset);
            return true;
        });
        if (lost || !nx_ac_awake()) return -EBUSY;
        if (cpu[d].status!=nx_epss::Missing) captured|=1u<<d;
    }
    if (!nx_ac_awake()) return -EBUSY;
    if (!captured) return -EIO;
    int n=snprintf(text,size,"epss=%s cpu_dc=%d/%d/%d alarm=%x/%x/%x writes=0",
        captured==7?"complete":"partial",int(heat.hottest[0]),int(heat.hottest[1]),
        int(heat.hottest[2]),heat.alarm[0],heat.alarm[1],heat.alarm[2]);
    if (n<=0 || unsigned(n)>=size) {*text=0;return -EOVERFLOW;}
    for (unsigned d=0;d<3;++d) {
        const auto &x=cpu[d];
        const auto left=size-unsigned(n);
        const int extra=snprintf(text+n,left," d%u=%s levels=%u top_khz=%u voters=%u req_khz=%u/%u lmh_khz=%u/%u",
            d,x.name(),x.levels,x.max,x.requests,x.lo,x.hi,x.first,x.last);
        if (extra<=0 || unsigned(extra)>=left) {*text=0;return -EOVERFLOW;}
        n+=extra;
    }
    return n;
}

extern "C" int nx_adc_status(char *text,unsigned size) {
#ifdef KERNEL
    return nx_tsens::monitorStatus(text,size,nx_adc_observe);
#else
    return nx_tsens::monitorStatus(text,size,nullptr);
#endif
}

extern "C" int nx_bcl_status(char *text,unsigned size) {
#ifdef KERNEL
    return nx_tsens::monitorStatus(text,size,nx_bcl_observe);
#else
    return nx_tsens::monitorStatus(text,size,nullptr);
#endif
}

extern "C" int nx_alarm_status(char *text,unsigned size) {
#ifdef KERNEL
    return nx_tsens::monitorStatus(text,size,nx_alarm_observe);
#else
    return nx_tsens::monitorStatus(text,size,nullptr);
#endif
}

extern "C" int nx_supply_status(char *text,unsigned size) {
#ifdef KERNEL
    return nx_tsens::monitorStatus(text,size,nx_supply_observe);
#else
    return nx_tsens::monitorStatus(text,size,nullptr);
#endif
}

extern "C" int nx_buses_status(char *text, unsigned size) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    if (!nx_tsens::passiveProfile()) {
        if (!nx_tsens::profile()) return -ENOTSUP;
        return nx_before_claim::runPads(text,size,[](char *s,unsigned cap,nx_before_claim::Ready ready) {
            return nx_pads::snapshot<nx_tsens::Region>(s,cap,[&]() {
                return !ready() || native_thermal_info[0] || readSleeping();
            });
        });
    }
    return nx_pads::snapshot<nx_tsens::Region>(text,size,[]() {
        return native_thermal_info[0] || readSleeping();
    });
}

extern "C" int nx_dp_switch_status(char *text, unsigned size) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    char dp[3] = {}, audio[3] = {};
    if (!nx_tsens::profile() ||
        (PE_parse_boot_arg_str("dp", dp, sizeof dp) && (dp[0]!='0' || dp[1])) ||
        !PE_parse_boot_arg_str("audio", audio, sizeof audio) || audio[0]!='0' || audio[1])
        return -ENOTSUP;
    return nx_dp_switch::snapshot<nx_tsens::Region>(text, size, []() {
        return native_thermal_info[0] || readSleeping();
    });
}

extern "C" int nx_tsens_status(char *text, unsigned size) {
    if (!text || size < 2) return -EINVAL;
    text[0] = 0;
    if (!nx_tsens::profile()) return -ENOTSUP;
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
    nx_tsens::Snapshot snap;
    for (unsigned c = 0; c < THERMAL_CONTROLLERS; ++c) {
        if (readSleeping()) return -EBUSY;
        snap.sample<nx_tsens::Region>(c);
    }
    if (native_thermal_info[0] || readSleeping()) return -EBUSY;
    return snap.report(text, size);
}

// A bounded, private snapshot for the port worker. No polling outside
// an explicit owner, no sysctl/cache mutation, no trip or cooling writes.
// Return positive for an actual trip, negative for unavailable evidence.
extern "C" int nx_usb_thermals() {
    if (!nx_tsens::profile()) return -ENOTSUP;
    nx_tsens::Snapshot snap;
    bool incomplete=false,trip=false;
    for (unsigned c=0;c<THERMAL_CONTROLLERS;++c) {
        if (!nx_ac_awake()) return -EBUSY;
        snap.sample<nx_tsens::Region>(c);
        if (!nx_ac_awake()) return -EBUSY;
        if (snap.valid[c]!=nx_tsens::wanted[c]) incomplete=true;
        if (snap.alarm[c]) trip=true;
        for (unsigned i=0;i<nx_tsens::slots[c];++i)
            if ((snap.valid[c]&(1u<<i)) && snap.zone[c][i]>=850) trip=true;
    }
    return trip ? 1 : incomplete ? -EIO : 0;
}
