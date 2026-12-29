// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the generated functions on inert register arrays. No I/O.
#include <assert.h>
#include <stdint.h>
#include "NxEusb2.h"
#include "NxUsbObserver.h"
#include "NxQmp.h"
#include "QcomQmpUsb3.h"
uint32_t nx_usb::ObserverGuard::state = 0;

struct Map {void release() {}};
struct Region {Map *map; volatile uint32_t *va;};
static Map mapped;
static uint32_t gcc[0x60000/4], coreRegs[0x3000/4], owners[768], scratch[1024], controller[1024];
static Region gGcc, gTcsrMap, gPhy, gScratch, gQmpPhy;
static uint32_t combo[0x3000/4];
constexpr uint64_t kGcc=1, kTcsr=2, kPhy=3, kQscratch=0x4800, kAppleWindow=5;
static int state, mappings, writes, qmp;
static bool claimed, pipe;
static uint32_t native_usb_stats[54];
static void stage(int x) {state=x;}
static bool mapRegion(Region &r, uint64_t base, uint64_t bytes) {
    ++mappings;
    if (base>=0xc440000 && base<0xc900000)
        assert((base==0xc440000 + 22*32 || base==0xc500000 + 22*4096) && bytes==32);
    r = {&mapped, base == kGcc ? gcc : base == 0xc400000 ? coreRegs :
         base == 0xc42d000 ? owners : base == kAppleWindow ? controller :
         base == 0x088e8000 ? combo : scratch};
    return true;
}
static bool sm8550_gcc_update32(volatile uint32_t *reg, uint32_t mask, uint32_t bits) {
    if (reg==gcc+0x39068/4) {
        assert(combo[0x1000/4]==0xc0 && combo[0x10/4]==3 && combo[0]==1);
        ++qmp;
        if (!pipe) return false;
    }
    *reg = (*reg & ~mask) | bits;
    return true;
}
static bool waitBits(volatile uint32_t *reg, unsigned mask, unsigned bits, int) {
    return (*reg & mask) == bits;
}
static bool clocksAndResets() {return true;}
static void phyInit() {}
static bool rcg(unsigned reg,unsigned val) {return reg==0x39070 && !val;}
static bool branch(unsigned reg) {return reg==0x39060 || reg==0x39064;}
static void barrier() {}
static void IOSleep(int) {}
static void IODelay(int) {}
struct Spmi {volatile uint32_t *core, *cnfg, *obs, *chn; uint64_t a,b; int apid;};
static uint8_t pmic[256];
static bool spmiWrite(const Spmi &s, int reg, int value) {
    assert(s.apid == 22); ++writes; pmic[reg]=uint8_t(value); return true;
}
static bool spmiRead(const Spmi &s, int reg, uint8_t *status) {
    assert(s.apid == 22); *status=pmic[reg]; return true;
}
enum {kRoleNone,kRoleDevice,kRoleHost,kUcsiPartnerUfp,kUcsiPartnerCableUfp,kUcsiPartnerDfp};
static int gVbusOn, gRoleLock=1, gRoleWanted;
static struct {bool status_valid,connected,usb; int partner;} gUcsi;
static void IOLockLock(int) {}
static void IOLockUnlock(int) {}
static void IOLockWakeup(int,int*,bool) {}
#include "Controller.inc"

int main() {
    assert(!bringUp(nullptr) && state == -18 && mappings == 0);
    auto claim=[](nx_qmp::Grant &g){
        const uint32_t status=0x202d0000;
        g.route={nx_qmp::Mode::Usb3,nx_qmp::Data::Device,true,false,1,2,status};
        g.cc={2,status,0xab,2,0,0x39,true};
        g.current=[](const nx_qmp::Grant &){return claimed;};
        return true;
    };
    assert(!bringUp(claim) && state == -18 && mappings == 0);
    assert(!bringUp([](nx_qmp::Grant &){return true;}) && state==-18 && !mappings);
    claimed=true;
    gcc[0x50018/4]=gcc[0x39004/4]=1u << 31; // stale legacy GDSCR
    assert(!bringUp(claim) && state == -3);
    gcc[0x5001c/4]=3u << 15;
    assert(!bringUp(claim) && state == -3);
    gcc[0x5001c/4]=gcc[0x39008/4]=2u << 15;
    coreRegs[0]=0x70000001;
    coreRegs[1]=768;
    pmic[4]=0xb; pmic[5]=0xe; pmic[8]=0x80;
    assert(!bringUp(claim) && state == -6 && !writes);
    coreRegs[0x2000/4+11]=0x7fd00;
    owners[11]=1;
    assert(!bringUp(claim) && state == -6 && !writes);
    coreRegs[0x2000/4+22]=0x7fd00;
    owners[11]=0;
    assert(!bringUp(claim) && state == -6 && !writes);
    owners[11]=1;
    coreRegs[1]=767;
    assert(!bringUp(claim) && state == -6 && !writes);
    coreRegs[1]=768;
    assert(!bringUp(claim) && state == -7 && writes && qmp == 1);
    pipe=true;
    assert(!bringUp(claim) && state == -9);
    controller[0x120/4]=0x33310000;
    assert(bringUp(claim) && state == 9);
    assert(qmp==3 && combo[0x1c/4]==3 && combo[0x1c44/4]==3 && combo[0x1f00/4]==0x68);
    assert(writes==4 && pmic[0x51]==10 && pmic[0x54]==3 && pmic[0x57]==4);
    assert(repeater(false,true) && writes==6 && pmic[0xe8]==64 && pmic[0xed]==64);
    assert(repeater(false,false) && writes==8 && !pmic[0xe8] && !pmic[0xed]);
    assert(repeater(true,false) && writes==8);
    wantRole(kRoleHost);
    assert(gRoleWanted == kRoleNone);
    gVbusOn=1;
    cableChanged();
    assert(gRoleWanted == kRoleDevice);
    gUcsi={true,true,true,kUcsiPartnerUfp};
    cableChanged();
    assert(gRoleWanted == kRoleNone);
    gUcsi.partner=kUcsiPartnerDfp;
    cableChanged();
    assert(gRoleWanted == kRoleDevice);
    gUcsi.connected=false;
    cableChanged();
    assert(gRoleWanted == kRoleNone);
}
