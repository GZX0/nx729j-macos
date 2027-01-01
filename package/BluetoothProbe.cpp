/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
#include <IOKit/pwr_mgt/RootDomain.h>
#endif
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <stdarg.h>
#include "qbt.h"
#include "qbt_geni.h"
#include "qbt_transport.h"
#include "Sm8550GeniUart.h"
#include "SmmuBypass.h"
#include "AppsSmmuLock.h"
#include "WcnPower.h"
#if defined(NX729J_WCN) && NX729J_WCN
#include <libkern/libkern.h>
#include "NxBtSession.h"
#include "NxBtStorage.h"
#else
#include "BluetoothFirmware.h"
#endif
#include "BluetoothHciTrace.h"

extern "C" int armcpu_spi_attach(uint32_t,bool,void(*)(void *),void *,uint32_t *,uint64_t *);
extern "C" int armcpu_spi_share(uint32_t,void(*)(void *),void *);
extern "C" int armcpu_spi_mask(uint32_t,bool);
extern "C" volatile int native_gpu_addon_stage;
extern "C" volatile uint32_t native_wifi_stats[29];
#if defined(NX729J_WCN) && NX729J_WCN
extern "C" volatile uint32_t native_wifi_mhi[16];
extern "C" int armcpu_nx_uart14_irq(uint32_t *);
#endif
extern "C" {
volatile uint64_t native_bluetooth_stats[32];
uint8_t native_bluetooth_boot_rx[512];
volatile uint32_t native_bluetooth_boot_rx_length;
uint8_t native_bluetooth_boot_tail[256];
volatile uint32_t native_bluetooth_boot_tail_length;
/* log-bluetooth=2: pins before TX, RX bytes before TX, then pins, engine status and download reports when startup returns. */
volatile uint32_t native_bluetooth_boot_state[12];
/* log-bluetooth=2: live pid and starts seen for bluetoothd, then for BlueTool. */
volatile uint32_t native_bluetooth_processes[4];
/* log-bluetooth=2: printable runs in controller output, which carry its assert text. */
char *volatile native_bluetooth_boot_text;
volatile uint32_t native_bluetooth_boot_text_length;
/* In-band sleep: wake indications sent, wake acknowledgements sent, sleep indications sent, clock stops undone by a wake
 * inside the stop, writes an idle UART refused, interrupts of the shared line that found the wake disarmed, RX stop timeouts, wakes taken. */
volatile uint64_t native_bluetooth_ibs[8];
/* Per HCI discovery command: sent, completed, status; then received report counts. */
volatile uint32_t native_bluetooth_discovery[18];
}
namespace {
struct bt_hci_trace *hci_trace;
void traceHci(void *, bool tx, uint8_t type, const uint8_t *data, size_t length) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    bt_hci_record(__atomic_load_n(&hci_trace, __ATOMIC_ACQUIRE), ns, tx, type, data, length);
}
struct Region {IOMemoryMap *map;volatile uint32_t *va;};
struct Bluetooth {
    Region gcc,uart,wrapper,tlmm,smmu;
    IOService *radio;
    IOBufferMemoryDescriptor *dma;
    struct smmu_plan domain;
    uint64_t dma_address;
    struct qbt_geni geni;
    struct qbt *core;
    uint64_t rx_sequence;
    uint32_t pending,rx_wake,power_request,started;
    uint32_t awdl_coex_want,awdl_coex_applied;
    volatile uint32_t sleep_requested,sleep_seq,sleep_acked;
    unsigned log,baud;
    uint8_t address[6];
    bool resources,powered,gated,clocked,serial_irq,wake_irq,service,initializing,loopback;
    bool sleep_quiesced,sleep_gated_by_us;
    uint8_t loop_rx[16];unsigned loop_length;
} bt;
constexpr unsigned kRx=79,kBtEnable=81;
#if !defined(NX729J_WCN) || !NX729J_WCN
constexpr unsigned kSwCtrl=82;
#endif
constexpr uint32_t kBtEnableCfg=(7u<<6)|(1u<<9); // bt-en-pins: 16 mA, no bias, output
// TLMM bits 0..1 are the pull, 2..5 the mux, drive 0 is 2 mA. The
// NX729J vendor_boot UART14 default state doubles as RX sleep pinctrl.
// qup2_se6 is function 1 on all four pins in pinctrl-sm8550.c.
constexpr uint32_t uartPinConfig(unsigned gpio, bool active) {
#if defined(NX729J_WCN) && NX729J_WCN
    const unsigned pull = gpio == 76 ? 0u : gpio == 77 ? 1u : gpio == 78 ? 3u : active ? 0u : 1u;
#else
    const unsigned pull = gpio >= 78 ? 3u : 1u;
#endif
    return (active ? 1u << 2 : 0u) | pull;
}
#if !defined(NX729J_WCN) || !NX729J_WCN
constexpr uint32_t kDmaBytes=32768;
bool map(Region &r,uint64_t base,size_t bytes) {
    if(r.va)return true;
    IODeviceMemory *memory=IODeviceMemory::withRange(base,bytes);
    r.map=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
    if(memory)memory->release();r.va=r.map?reinterpret_cast<volatile uint32_t *>(r.map->getVirtualAddress()):nullptr;
    return r.va!=nullptr;
}
#endif
void barrier(){__asm__ volatile("dsb sy" ::: "memory");}
uint64_t nowNs(void *){uint64_t ns;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns;}
void wake(void *){__atomic_store_n(&bt.pending,1u,__ATOMIC_RELEASE);thread_wakeup((event_t)&bt.pending);}
void waitUntil(void *,uint64_t deadline) {
    if(__atomic_exchange_n(&bt.pending,0u,__ATOMIC_ACQ_REL))return;
    if(deadline==UINT64_MAX)assert_wait((event_t)&bt.pending,THREAD_UNINT);
    else {uint64_t absolute;nanoseconds_to_absolutetime(deadline,&absolute);assert_wait_deadline((event_t)&bt.pending,THREAD_UNINT,absolute);}
    if(__atomic_exchange_n(&bt.pending,0u,__ATOMIC_ACQ_REL))clear_wait(current_thread(),THREAD_AWAKENED);
    else thread_block(THREAD_CONTINUE_NULL);
}
uint32_t urd(void *,uint32_t reg){return bt.uart.va[reg/4];}
void uwr(void *,uint32_t reg,uint32_t value){bt.uart.va[reg/4]=value;barrier();}
uint32_t grd(void *,uint32_t reg){return bt.gcc.va[reg/4];}
void gwr(void *,uint32_t reg,uint32_t value){bt.gcc.va[reg/4]=value;barrier();}
void delay(void *,unsigned us){IODelay(us);}
void dmaBarrier(void *){barrier();}
void dmaSync(void *,const struct qbt_dma_buffer *buffer,size_t bytes,bool device,bool tx) {
    // Match the board's touch path: cached RAM behind the firmware bypass bank.
    if(bytes && (device || !tx)) {
        uint64_t ctr;__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
        size_t line=4u<<((ctr>>16)&15);
        uintptr_t at=reinterpret_cast<uintptr_t>(buffer->bytes)&~(line-1);
        uintptr_t end=reinterpret_cast<uintptr_t>(buffer->bytes)+bytes;
        for(;at<end;at+=line) {
            if(tx)__asm__ volatile("dc cvac, %0"::"r"(at):"memory");
            else if(device)__asm__ volatile("dc civac, %0"::"r"(at):"memory");
            else __asm__ volatile("dc ivac, %0"::"r"(at):"memory");
        }
    }
    barrier();
}
#if !defined(NX729J_WCN) || !NX729J_WCN
uint32_t srd(void *,uint32_t reg){return bt.smmu.va[reg/4];}
void swr(void *,uint32_t reg,uint32_t value){bt.smmu.va[reg/4]=value;barrier();}
#endif
void irqMask(void *,bool masked) {
    if(bt.serial_irq)(void)armcpu_spi_mask(SM8550_UART14_INTID,masked);
}
void serialIrq(void *){qbt_geni_irq(&bt.geni);}
void pin(unsigned gpio,uint32_t cfg,int output=-1) {
    if(output>=0)bt.tlmm.va[(gpio*4096+4)/4]=output?2:0;
    bt.tlmm.va[gpio*4096/4]=cfg;barrier();
}
[[maybe_unused]] void rxIrq(void *) {
    volatile uint32_t *r=bt.tlmm.va+kRx*4096/4;
    if(!(r[3]&1))return;
    /* Raw status stays on after the wake is disarmed, so every UART start bit latches it again, and each pin of the
     * shared TLMM summary line calls this handler. Only the armed interrupt is a wake. */
    if(!(r[2]&1)){native_bluetooth_ibs[5]=native_bluetooth_ibs[5]+1;return;}
    r[2]&=~1u;r[3]=0;barrier();
    native_bluetooth_ibs[7]=native_bluetooth_ibs[7]+1;
    __atomic_store_n(&bt.rx_wake,1u,__ATOMIC_RELEASE);wake(nullptr);
}
void disarmRxWake() {
#if !defined(NX729J_WCN) || !NX729J_WCN
    bt.tlmm.va[(kRx*4096+8)/4]&=~1u;
    bt.tlmm.va[(kRx*4096+12)/4]=0;
    pin(kRx,uartPinConfig(kRx,true));
#endif
}
bool serialClock(bool enabled) {
    if(!sm8550_geni_uart14_vote(bt.gcc.va+0x52010/4,enabled))return false;
    if(!enabled){bt.clocked=false;return true;}
    for(unsigned i=0;i<1000;i++){if(!(grd(nullptr,0x1e754)&(1u<<31))){bt.clocked=true;return true;}IODelay(1);}
    return false;
}
size_t rxBytes(void *,const uint8_t *bytes,size_t n) {
    if(bt.loopback) {
        size_t count=sizeof(bt.loop_rx)-bt.loop_length;if(count>n)count=n;
        memcpy(bt.loop_rx+bt.loop_length,bytes,count);bt.loop_length+=(unsigned)count;
        return n;
    }
    if(bt.log>=2 && bt.initializing) {
        uint32_t at=__atomic_load_n(&native_bluetooth_boot_rx_length,__ATOMIC_RELAXED);
        size_t count=sizeof(native_bluetooth_boot_rx)-at;if(count>n)count=n;
        if(count) {
            memcpy(native_bluetooth_boot_rx+at,bytes,count);
            __atomic_store_n(&native_bluetooth_boot_rx_length,at+(uint32_t)count,__ATOMIC_RELEASE);
        }
        static char run[96];static unsigned runLength;
        for(size_t i=0;i<n;i++) {
            uint8_t c=bytes[i];
            if(c>=32 && c<127 && runLength<sizeof(run)-1){run[runLength++]=(char)c;continue;}
            if(runLength>=12 && memchr(run,' ',runLength)) {
                uint32_t at=native_bluetooth_boot_text_length;
                if(native_bluetooth_boot_text && at+runLength+1<8192) {
                    memcpy(native_bluetooth_boot_text+at,run,runLength);native_bluetooth_boot_text[at+runLength]='|';
                    __atomic_store_n(&native_bluetooth_boot_text_length,at+runLength+1,__ATOMIC_RELEASE);
                }
            }
            runLength=0;
        }
        uint32_t tail=__atomic_load_n(&native_bluetooth_boot_tail_length,__ATOMIC_RELAXED);
        for(size_t i=0;i<n;i++)native_bluetooth_boot_tail[(tail+i)%sizeof(native_bluetooth_boot_tail)]=bytes[i];
        __atomic_store_n(&native_bluetooth_boot_tail_length,tail+(uint32_t)n,__ATOMIC_RELEASE);
    }
    bt.rx_sequence+=n;return qbt_receive(bt.core,bytes,n);
}
size_t nativeRx(void *,const uint8_t *bytes,size_t n){return qbt_transport_receive(bytes,(uint32_t)n);}
size_t writeUart(void *,const uint8_t *p,size_t n){return qbt_geni_write(&bt.geni,p,n);}
bool drained(void *){return bt.gated || qbt_geni_drained(&bt.geni);}
int flow(void *,bool enabled){qbt_geni_set_flow(&bt.geni,enabled);return 0;}
void pump(void *) {
    if(bt.log>=2 && bt.initializing) {
        struct qbt_stats stats;qbt_get_stats(bt.core,&stats);
        native_bluetooth_stats[3]=stats.tx_bytes;native_bluetooth_stats[4]=stats.rx_bytes;
        native_bluetooth_boot_state[10]=(uint32_t)stats.tlv_acks|((uint32_t)stats.tlv_sent<<16);
        native_bluetooth_boot_state[11]=(uint32_t)stats.hardware_errors|((uint32_t)stats.last_hardware_error<<8)|((uint32_t)stats.tlv_final_status<<16);
    }
    if(__atomic_exchange_n(&bt.rx_wake,0u,__ATOMIC_ACQ_REL) && bt.powered) {
        qbt_rx_wake(bt.core);
        /* The GPIO consumed the first IBS wake byte while the UART was gated. It counts as received, so a clock stop
         * in progress (quiesce() pumps too) sees it and backs out. */
        const uint8_t wakeByte=0xfd;bt.rx_sequence++;(void)qbt_receive(bt.core,&wakeByte,1);
    }
    if(!bt.gated) {
        if(qbt_geni_service(&bt.geni))wake(nullptr);
        if(bt.geni.state==QBT_GENI_FAILED)qbt_fail(bt.core,bt.geni.error);
    }
}
int quiesce() {
    uint64_t end=nowNs(nullptr)+40000000ULL;
    for(;;) {
        int e=qbt_geni_quiesce(&bt.geni);if(!e)return 0;
        if(e!=-EINPROGRESS && e!=-EBUSY)return e;
        pump(nullptr);if(bt.geni.state==QBT_GENI_STOPPED)return 0;
        if(nowNs(nullptr)>=end)return -ETIMEDOUT;
        uint64_t next=qbt_geni_deadline(&bt.geni);if(next>end)next=end;waitUntil(nullptr,next);
    }
}
int clockVote(void *,bool enabled) {
#if defined(NX729J_WCN) && NX729J_WCN
    // No shared TLMM summary handler on this board. Never arm/clear
    // GPIO79 or claim to have a wake path. QBT keeps its clock vote on
    // when clock(false) returns busy, and can still process in-band sleep.
    if (!enabled) return -EBUSY;
    return bt.clocked && !bt.gated ? 0 : -EIO;
#else
    if(enabled) {
        if(!bt.gated)return 0;
        if(!serialClock(true))return -EIO;
        disarmRxWake();IODelay(10);bt.gated=false;
        return qbt_geni_resume(&bt.geni);
    }
    if(bt.gated)return 0;
    uint64_t sequence=bt.rx_sequence;
    int e=quiesce();if(e)return e;
    if(sequence!=bt.rx_sequence || qbt_transport_tx_pending()) {qbt_geni_resume(&bt.geni);return -EBUSY;}
    volatile uint32_t *r=bt.tlmm.va+kRx*4096/4;
    r[2]=0;r[3]=0;pin(kRx,uartPinConfig(kRx,false));
    r[2]=(3u<<5)|(2u<<2)|(1u<<4)|1u;barrier();
    if(!(r[1]&1) || (r[3]&1)) {disarmRxWake();qbt_geni_resume(&bt.geni);return -EBUSY;}
    /* Leave RTS ready so the controller can send its IBS wake indication. */
    uwr(nullptr,0x2ac,0x80000001u);
    bt.gated=true;
    if(!serialClock(false)){bt.gated=false;disarmRxWake();qbt_geni_resume(&bt.geni);return -EIO;}
    return 0;
#endif
}
int setRate(void *,uint32_t baud) {
    int e=quiesce();if(e)return e;
    uint32_t hz=0;struct sm8550_geni_clock_io io={nullptr,grd,gwr,delay};
    e=sm8550_geni_uart14_source(&io,baud,&hz);
    if(!e)e=qbt_geni_set_rate(&bt.geni,baud,hz,16);
    if(!e)e=qbt_geni_resume(&bt.geni);
    if(!e)bt.baud=baud;return e;
}
void *allocate(void *,size_t n){return IOMallocData(n);}
void release(void *,void *p,size_t n){IOFreeData(p,n);}
#if defined(NX729J_WCN) && NX729J_WCN
// One synchronous QBT executor. Retain the backing store even on a failed
// boot if the caller has not yet returned the firmware buffer.
struct {
    nx_bt::Session session;
    NxBtStorage storage;
    bool closing;
} nxFirmware{};
bool finishFirmware() {
    const bool complete = nxFirmware.session.end();
    nxFirmware.closing = !nxFirmware.session.idle();
    if (!nxFirmware.closing) nx_bt_storage_close(&nxFirmware.storage);
    return complete;
}
int firmware(void *, const char *name, const uint8_t **data, size_t *size) {
    return nx_bt::Session::get(&nxFirmware.session, name, data, size);
}
void firmwarePut(void *, const uint8_t *data, size_t size) {
    nx_bt::Session::put(&nxFirmware.session, data, size);
    if (nxFirmware.closing) (void)finishFirmware();
}
int bootWithFirmware(qbt *core, const uint8_t address[6]) {
    if (!nxFirmware.session.idle()) return -EBUSY;
    auto &s = nxFirmware.storage;
    const int opened = nx_bt_storage_open(&s);
    if (opened || !nxFirmware.session.begin(core, s.volume, s.hash, s.scratch, s.capacity)) {
        nx_bt_storage_close(&s);
        return opened ? -opened : -EINVAL;
    }
    const int result = qbt_boot(core, nx_bt::Transport::baud, address);
    const bool complete = finishFirmware();
    if (nxFirmware.session.failure() != NxBtOk)
        printf("[bluetooth firmware] part=%u result=%d\n",
               nxFirmware.session.failurePart(), int(nxFirmware.session.failure()));
    return result ? result : (complete ? 0 : -EIO);
}
#else
int firmware(void *,const char *name,const uint8_t **data,size_t *size) {
    uint8_t *bytes=nullptr;int e=sheng_bt_firmware_read(name,&bytes,size);*data=bytes;return -e;
}
void firmwarePut(void *,const uint8_t *data,size_t size){sheng_bt_firmware_release(const_cast<uint8_t *>(data),size);}
#endif
void log(void *,int level,const char *line){if(level<=3 || bt.log)printf("[bluetooth] %s\n",line);}
#if defined(NX729J_WCN) && NX729J_WCN
nx_bt::Transport::Source nxTransport(IORegistryEntry *node) {
    using Transport = nx_bt::Transport;
    if (SM8550_UART14_BASE != 0x898000 || SM8550_UART14_INTID != 461 + 32)
        return Transport::Invalid;
    // Retain each property until resolve() has finished with the byte views.
    // A retained registry entry alone cannot pin a replaced property.
    auto data = [](OSObject *property) -> Transport::Data {
        OSData *p = property ? OSDynamicCast(OSData, property) : nullptr;
        if (!p) return {};
        return {p->getBytesNoCopy(), p->getLength()};
    };
    IORegistryEntry *wlan = IORegistryEntry::fromPath("/arm-io/wlan", gIODTPlane);
    OSObject *const properties[] = {
        wlan ? wlan->copyProperty("compatible") : nullptr,
        node ? node->copyProperty("compatible") : nullptr,
        node ? node->copyProperty("transport-encoding") : nullptr,
        node ? node->copyProperty("transport-speed") : nullptr
    };
    const auto source = Transport::resolve(data(properties[0]), node != nullptr,
        data(properties[1]), data(properties[2]), data(properties[3]));
    for (auto *property : properties) if (property) property->release();
    if (wlan) wlan->release();
    return source;
}
#endif
[[maybe_unused]] bool address() {
    IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    OSData *id=chosen?OSDynamicCast(OSData,chosen->getProperty("unique-chip-id")):nullptr;
    if(!id || id->getLength()<8){if(chosen)chosen->release();return false;}
    uint64_t hash=0xcbf29ce484222325ULL;
    static const char domain[]="unixnu-bluetooth";
    for(unsigned i=0;i<sizeof(domain)-1;i++)hash=(hash^(uint8_t)domain[i])*0x100000001b3ULL;
    const uint8_t *seed=static_cast<const uint8_t *>(id->getBytesNoCopy());
    bool nonzero=false;
    for(unsigned i=0;i<id->getLength();i++){nonzero|=seed[i]!=0;hash=(hash^seed[i])*0x100000001b3ULL;}
    bool published=false;
    if(nonzero) {
        for(unsigned i=0;i<6;i++)bt.address[i]=(uint8_t)(hash>>(i*8));
        bt.address[0]=(bt.address[0]&0xfe)|2;
        IORegistryEntry *node=IORegistryEntry::fromPath("/arm-io/bluetooth",gIODTPlane);
#if defined(NX729J_WCN) && NX729J_WCN
        uint32_t wire=nx_bt::Transport::encoding,baud=nx_bt::Transport::baud;
        const bool valid=nxTransport(node)!=nx_bt::Transport::Invalid;
#else
        OSData *encoding=node?OSDynamicCast(OSData,node->getProperty("transport-encoding")):nullptr;
        OSData *speed=node?OSDynamicCast(OSData,node->getProperty("transport-speed")):nullptr;
        uint32_t wire=0,baud=0;
        if(encoding && encoding->getLength()==4)memcpy(&wire,encoding->getBytesNoCopy(),4);
        if(speed && speed->getLength()==4)memcpy(&baud,speed->getBytesNoCopy(),4);
        const bool valid=node && wire==1 && baud==3200000;
#endif
        if(valid) {
            published=chosen->setProperty("mac-address-bluetooth0",bt.address,6) &&
                (!node || node->setProperty("local-mac-address",bt.address,6));
            if(published && !bt.radio) {
                IOService *radio=new IOService;
                if(radio && radio->init()) {
                    radio->setName("bluetooth");
                    published=radio->setProperty("device_type","bluetooth") &&
#if defined(NX729J_WCN) && NX729J_WCN
                        radio->setProperty("transport-encoding",&wire,sizeof wire) &&
                        radio->setProperty("transport-speed",&baud,sizeof baud) &&
#else
                        radio->setProperty("transport-encoding",encoding) &&
                        radio->setProperty("transport-speed",speed) &&
#endif
                        radio->setProperty("local-mac-address",bt.address,6);
                    IOService *provider=IOService::getPlatform();
                    if(published && provider && radio->attach(provider)) {
                        bt.radio=radio;radio->registerService();
                    } else {published=false;radio->release();}
                } else {published=false;if(radio)radio->release();}
            }
        }
        if(node)node->release();
    }
    chosen->release();return published;

}
int resources() {
#if defined(NX729J_WCN) && NX729J_WCN
    // DTBO14 also enables SE0. Even a future caller must not use the
    // tablet's identity DMA mapping or claim all pins on QUP2.
    return -ENOTSUP;
#else
    if(bt.resources)return 0;
    if(!map(bt.gcc,0x100000,0x80000) || !map(bt.uart,SM8550_UART14_BASE,0x4000) ||
        !map(bt.wrapper,SM8550_QUP2_BASE,0x2000) || !map(bt.tlmm,0xf100000,0x60000) || !map(bt.smmu,0x15000000,0xd0000))return -ENOMEM;
    if(!address())return -ENOENT;
    const IOOptionBits options=static_cast<IOOptionBits>(kIODirectionInOut)|static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous)|static_cast<IOOptionBits>(kIOMemoryMapperNone);
    if(!bt.dma)bt.dma=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,options,kDmaBytes,4096);
    if(!bt.dma)return -ENOMEM;
    IOByteCount contiguous=0;
    uint64_t pa=bt.dma->getPhysicalSegment(0,&contiguous,kIOMemoryMapperNone);
    if(!pa || contiguous<kDmaBytes)return -EIO;
    AppsSmmuLock guard;if(!guard.ready())return -ENOMEM;
    struct smmu_io io={nullptr,srd,swr};
    bt.domain=smmu_plan_bypass(&io,SM8550_QUP2_SID,pa,kDmaBytes);
    const char *error=bt.domain.error?bt.domain.error:smmu_configure_bypass(&io,&bt.domain,SM8550_QUP2_SID);
    if(error) {
        printf("[bluetooth dma] slot=%u bank=%u result=%s\n",bt.domain.slot,bt.domain.bank,error);
        return -EIO;
    }
    bt.dma_address=pa;
    printf("[bluetooth dma] bypass slot=%u bank=%u pa=%llx bytes=%u\n",bt.domain.slot,bt.domain.bank,pa,kDmaBytes);
    bt.resources=true;return 0;
#endif
}
int stopEngine() {
    irqMask(nullptr,true);uwr(nullptr,0xe1c,0);
    if((urd(nullptr,0x40)&0x1001) || (urd(nullptr,0xe40)&3)) {
        uwr(nullptr,0x604,2);uwr(nullptr,0x634,2);
        unsigned i=0;for(;i<1000 && (urd(nullptr,0x40)&0x1001);i++)IODelay(1);
        if(i==1000)return -ETIMEDOUT;
        uwr(nullptr,0xc58,1);uwr(nullptr,0xd58,1);
        for(i=0;i<1000 && (urd(nullptr,0xe40)&3);i++)IODelay(1);
        if(i==1000)return -ETIMEDOUT;
    }
    uwr(nullptr,0x618,UINT32_MAX);uwr(nullptr,0x648,UINT32_MAX);
    uwr(nullptr,0xc44,UINT32_MAX);uwr(nullptr,0xd44,UINT32_MAX);
    bt.geni.state=QBT_GENI_OFF;bt.geni.rx_busy=bt.geni.tx_busy=false;
    return 0;
}
uint32_t linePins() {
#if defined(NX729J_WCN) && NX729J_WCN
    // SW_CTRL is shared with CNSS. Its level is not part of UART14.
    static const uint8_t pins[]={76,77,78,79,kBtEnable};
#else
    static const uint8_t pins[]={76,77,78,79,kBtEnable,kSwCtrl};
#endif
    uint32_t bits=0;
    for(unsigned i=0;i<sizeof(pins);i++)bits|=(bt.tlmm.va[(pins[i]*4096u+4)/4]&1u)<<i;
    return bits;
}
int prepareEngine() {
    uint8_t *bytes=static_cast<uint8_t *>(bt.dma->getBytesNoCopy());
    struct qbt_dma_buffer tx={bytes,bt.dma_address,QBT_GENI_TX_SIZE},rx[QBT_GENI_RX_COUNT];
    for(unsigned i=0;i<QBT_GENI_RX_COUNT;i++)rx[i]={bytes+4096+i*QBT_GENI_RX_SIZE,bt.dma_address+4096+i*QBT_GENI_RX_SIZE,QBT_GENI_RX_SIZE};
    struct qbt_geni_ops ops={nullptr,urd,uwr,dmaBarrier,dmaSync,nowNs,irqMask,wake,rxBytes};
    int e=qbt_geni_prepare(&bt.geni,&ops,&tx,rx);if(e)return e;
    native_bluetooth_stats[14]=5;
    uint32_t hz;struct sm8550_geni_clock_io clocks={nullptr,grd,gwr,delay};
    e=sm8550_geni_uart14_source(&clocks,115200,&hz);if(e)return e;
    e=qbt_geni_set_rate(&bt.geni,115200,hz,16);if(e)return e;
    bt.baud=115200;return 0;
}
/* log-bluetooth=2, controller still in reset: GENI's internal loopback checks DMA,
 * cache maintenance and packing without the controller. Stats[30] holds received
 * length, bit 16 sent, bit 17 match; stats[31] the first received bytes. */
int loopbackCheck() {
    static const uint8_t pattern[16]={0x01,0x55,0xaa,0x00,0xff,0x04,0x0e,0x7e,0x81,0x42,0x24,0x18,0x10,0x20,0x40,0x80};
    uwr(nullptr,0x22c,3);bt.loopback=true;bt.loop_length=0;
    int e=qbt_geni_start(&bt.geni);
    size_t sent=e?0:qbt_geni_write(&bt.geni,pattern,sizeof(pattern));
    uint64_t end=nowNs(nullptr)+50000000ULL;
    while(sent && bt.loop_length<sizeof(pattern) && bt.geni.state==QBT_GENI_RUN && nowNs(nullptr)<end) {
        if(!qbt_geni_service(&bt.geni))IOSleep(1);
    }
    uint64_t first=0;memcpy(&first,bt.loop_rx,bt.loop_length<8?bt.loop_length:8);
    native_bluetooth_stats[31]=first;
    native_bluetooth_stats[30]=bt.loop_length|(sent?1u<<16:0)|(bt.loop_length==sizeof(pattern) && !memcmp(bt.loop_rx,pattern,sizeof(pattern))?1u<<17:0);
    /* Stopping exercises the same cancel path as a baud change. */
    e=bt.geni.state==QBT_GENI_RUN?quiesce():-EIO;
    bt.loopback=false;uwr(nullptr,0x22c,0);
    if(!e && bt.geni.state==QBT_GENI_STOPPED)return 0;
    e=stopEngine();if(e)return e;
    return prepareEngine();
}
int powerOn() {
    if(bt.powered)return 0;
    native_bluetooth_stats[14]=1;int e=resources();if(e)return e;
    native_bluetooth_stats[14]=2;
    e=sheng_wcn_power_get(SHENG_WCN_BLUETOOTH);if(e)return -e;
    bt.powered=true;bt.gated=true;
    native_bluetooth_stats[14]=3;
    /* The controller leaves reset with RTS low: UART function only after it has settled. */
    for(unsigned gpio=76;gpio<=79;gpio++)pin(gpio,uartPinConfig(gpio,false));
#if !defined(NX729J_WCN) || !NX729J_WCN
    pin(kSwCtrl,1u);
#endif
    pin(kBtEnable,kBtEnableCfg,0);IOSleep(100);
    if(!sm8550_gcc_update32(bt.gcc.va+0x52018/4,0,1u))return -EIO;
    for(unsigned i=0;i<1000 && !(grd(nullptr,0)&(1u<<31));i++)IODelay(1);
    if(!(grd(nullptr,0)&(1u<<31)) || !serialClock(true))return -EIO;
    bt.gated=false;
    native_bluetooth_stats[11]=urd(nullptr,0x68);native_bluetooth_stats[12]=bt.wrapper.va[1];
    native_bluetooth_stats[13]=grd(nullptr,0x52010);native_bluetooth_stats[14]=4;
    if(bt.wrapper.va[1]<0x20050000)return -ENOTSUP;
    if(((urd(nullptr,0x68)>>8)&255)!=2)return -ENXIO;
    e=stopEngine();if(e)return e;
    e=prepareEngine();if(e)return e;
    if(!bt.serial_irq){e=armcpu_spi_attach(SM8550_UART14_INTID,false,serialIrq,nullptr,nullptr,nullptr);if(e)return -EIO;bt.serial_irq=true;irqMask(nullptr,true);}
#if !defined(NX729J_WCN) || !NX729J_WCN
    if(!bt.wake_irq){e=armcpu_spi_share(240,rxIrq,nullptr);if(e)return -EIO;bt.wake_irq=true;}
#endif
    if(bt.log>=2){e=loopbackCheck();if(e)return e;}
    pin(kBtEnable,kBtEnableCfg,1);IOSleep(60);
    for(unsigned gpio=76;gpio<=79;gpio++)pin(gpio,uartPinConfig(gpio,true));
    disarmRxWake();
    e=qbt_geni_start(&bt.geni);if(e)return e;
    native_bluetooth_stats[14]=6;
    bt.initializing=true;
    if(bt.log>=2) {
        /* Bytes seen here precede the first command: controller output, not a reply. */
        for(unsigned i=0;i<20;i++){pump(nullptr);IOSleep(1);}
        native_bluetooth_boot_state[0]=linePins();
        native_bluetooth_boot_state[1]=__atomic_load_n(&native_bluetooth_boot_rx_length,__ATOMIC_ACQUIRE);
    }
#if defined(NX729J_WCN) && NX729J_WCN
    e=bootWithFirmware(bt.core, bt.address);
#else
    e=qbt_boot(bt.core,3200000,bt.address);
#endif
    bt.initializing=false;
    if(bt.log>=2) {
        static const uint32_t regs[]={0x40,0x610,0x640,0xc40,0xd40,0x800,0xd54};
        native_bluetooth_boot_state[2]=linePins();
        for(unsigned i=0;i<7;i++)native_bluetooth_boot_state[3+i]=bt.clocked?urd(nullptr,regs[i]):0;
        struct qbt_stats stats;qbt_get_stats(bt.core,&stats);
        native_bluetooth_boot_state[10]=(uint32_t)stats.tlv_acks|((uint32_t)stats.tlv_sent<<16);
        native_bluetooth_boot_state[11]=(uint32_t)stats.hardware_errors|((uint32_t)stats.last_hardware_error<<8)|((uint32_t)stats.tlv_final_status<<16);
    }
    return e;
}
int powerOff() {
    if(!bt.powered)return 0;
    qbt_set_service(bt.core,false);bt.service=false;
    int e=0;
    if(bt.geni.state!=QBT_GENI_OFF) {
        if(bt.gated){int resumed=clockVote(nullptr,true);if(!e)e=resumed;}
        if(bt.clocked){int shutdown=qbt_shutdown(bt.core);if(!e)e=shutdown;}
    }
    if(bt.clocked && bt.geni.state!=QBT_GENI_OFF){int stopped=quiesce();if(!e)e=stopped;}
    irqMask(nullptr,true);disarmRxWake();pin(kBtEnable,kBtEnableCfg,0);IOSleep(100);
    int retired=bt.clocked?stopEngine():0;if(!e)e=retired;
    if(!retired)bt.gated=serialClock(false);
#if defined(NX729J_WCN) && NX729J_WCN
    // vendor_boot shutdown pinctrl returns all UART lines to their
    // default state. Do not switch the pads under active DMA.
    if(!retired && bt.gated) {
        for(unsigned gpio=76;gpio<=79;gpio++)pin(gpio,uartPinConfig(gpio,false));
    } else if(!e)e=-EIO;
#endif
    bt.powered=false;__atomic_store_n(&bt.rx_wake,0u,__ATOMIC_RELEASE);
    int released=sheng_wcn_power_put(SHENG_WCN_BLUETOOTH);if(!e)e=-released;
    return e;
}
int requestPower(void *,bool enabled) {
    uint32_t expected=0;
    if(!__atomic_compare_exchange_n(&bt.power_request,&expected,enabled?1u:2u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
    wake(nullptr);return 0;
}
void powerResult(bool enabled,int error) {
    struct qbt_info info;qbt_get_info(bt.core,&info);
    native_bluetooth_stats[17]=info.product;native_bluetooth_stats[18]=info.soc;
    native_bluetooth_stats[19]=((uint32_t)info.rom<<16)|info.patch;
    if(enabled && !error)native_bluetooth_stats[14]=7;
    qbt_transport_power_result(enabled,error<0?-error:error,info.firmware,info.baud);
    native_bluetooth_stats[20]=(unsigned)bt.powered|((unsigned)bt.gated<<1)|((unsigned)bt.clocked<<2);
    native_bluetooth_stats[21]=sheng_wcn_power_owners();
    native_bluetooth_stats[0]=error?3:enabled?2:0;native_bluetooth_stats[1]=(uint64_t)(int64_t)error;
    printf("[bluetooth] power=%u result=%d baud=%u\n",enabled,error,info.baud);
    if(error && bt.geni.error)printf("[bluetooth uart] error=%d irq=%x/%x/%x/%x\n",bt.geni.error,bt.geni.fault_irq[0],bt.geni.fault_irq[1],bt.geni.fault_irq[2],bt.geni.fault_irq[3]);
}
void sleepQuiesceOnWorker() {
    if (!bt.sleep_quiesced) {
        if (bt.powered) {
            if (!bt.gated) {
                int ce = clockVote(nullptr, false);
                if (ce == 0) {
                    bt.sleep_gated_by_us = true;
                } else {
                    // Fallback if IBS clockVote raced with active traffic: force UART14 DMA quiesce before platform sleep.
                    if (bt.geni.state == QBT_GENI_RUN) (void)quiesce();
                    irqMask(nullptr, true);
                    uwr(nullptr, 0x2ac, 0x80000001u);
                    if (bt.clocked && serialClock(false)) bt.gated = true;
                    bt.sleep_gated_by_us = true;
                }
            } else {
                bt.sleep_gated_by_us = false;
            }
        }
        bt.sleep_quiesced = true;
    }
    __atomic_store_n(&bt.sleep_acked, __atomic_load_n(&bt.sleep_seq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
}
void sleepResumeOnWorker() {
    if (!bt.sleep_quiesced) return;
    bt.sleep_quiesced = false;
    if (!bt.powered) {bt.sleep_gated_by_us = false; return;}
    if (bt.sleep_gated_by_us) {
        bt.sleep_gated_by_us = false;
        if (bt.gated) (void)clockVote(nullptr, true);
        else if (bt.geni.state == QBT_GENI_STOPPED) (void)qbt_geni_resume(&bt.geni);
        irqMask(nullptr, false);
    }
}
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IONotifier *gBtSleepNotifier;
IOReturn btSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t);
#endif
[[maybe_unused]] void worker(void *,wait_result_t) {
    thread_set_thread_name(current_thread(),"bluetooth");
    struct qbt_platform ops={nullptr,allocate,release,nowNs,writeUart,drained,setRate,flow,clockVote,pump,waitUntil,nativeRx,firmware,firmwarePut,log,nullptr};
    if (bt.log >= 3) {
        struct bt_hci_trace *trace = static_cast<struct bt_hci_trace *>(IOMallocZeroData(sizeof(*trace)));
        __atomic_store_n(&hci_trace, trace, __ATOMIC_RELEASE);
        if (trace) ops.trace_hci = traceHci;
        else printf("[bluetooth hci] allocation failed\n");
    }
    bt.core=qbt_create(&ops);if(!bt.core){native_bluetooth_stats[0]=3;return;}
    struct qbt_transport_ops transport={nullptr,wake,requestPower};
    int e=qbt_transport_init(&transport);if(e){native_bluetooth_stats[0]=3;return;}
    while(native_gpu_addon_stage<1)waitUntil(nullptr,nowNs(nullptr)+10000000ULL);
    /* Wi-Fi settles WLAN_EN and the shared supplies first; its failure stage is negative. */
    unsigned wifi=0;PE_parse_boot_argn("wifi",&wifi,sizeof(wifi));
    if(wifi>=2) {
        uint64_t end=nowNs(nullptr)+15000000000ULL;
        while(nowNs(nullptr)<end) {
            int32_t stage=(int32_t)native_wifi_stats[0];
            if(stage<0 || stage>=17)break;
            waitUntil(nullptr,nowNs(nullptr)+10000000ULL);
        }
    }
    e=powerOn();if(e)(void)powerOff();powerResult(true,e);
    uint64_t health=nowNs(nullptr)+1000000000ULL,closeAt=0;
    for(;;) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        if (!gBtSleepNotifier && IOService::getPMRootDomain()) {
            gBtSleepNotifier = registerSleepWakeInterest(btSleepWake, nullptr, nullptr);
        }
#endif
        if (__atomic_load_n(&bt.sleep_requested, __ATOMIC_ACQUIRE)) {
            sleepQuiesceOnWorker();
            waitUntil(nullptr, UINT64_MAX);
            continue;
        }
        if (bt.sleep_quiesced) sleepResumeOnWorker();
        uint32_t command=__atomic_exchange_n(&bt.power_request,0u,__ATOMIC_ACQ_REL);
        if(command){e=command==1?powerOn():powerOff();if(e && command==1)(void)powerOff();powerResult(command==1,e);}
        if(bt.powered) {
            pump(nullptr);bool active=qbt_transport_active();
            if(active!=bt.service){qbt_set_service(bt.core,active);bt.service=active;closeAt=active?0:nowNs(nullptr)+500000000ULL;}
            uint32_t wantCoex=__atomic_load_n(&bt.awdl_coex_want,__ATOMIC_ACQUIRE);
            if(wantCoex!=bt.awdl_coex_applied){bt.awdl_coex_applied=wantCoex;qbt_set_wifi_coex(bt.core,wantCoex!=0);}
            uint8_t tx[2048];size_t room=qbt_transmit_capacity(bt.core);
            if(room>sizeof(tx))room=sizeof(tx);
            if(room){uint32_t n=qbt_transport_tx_take(tx,(uint32_t)room);if(n && qbt_transmit(bt.core,tx,n))e=-EIO;}
            qbt_step(bt.core);
            struct qbt_info info;qbt_get_info(bt.core,&info);
            if(info.state==3 || bt.geni.state==QBT_GENI_FAILED || (closeAt && nowNs(nullptr)>=closeAt)) {
                int error=info.state==3?info.error:bt.geni.error;
                (void)powerOff();powerResult(false,error);closeAt=0;
            }
        }
        uint64_t t=nowNs(nullptr);
        if(t>=health) {
            struct qbt_stats stats;qbt_get_stats(bt.core,&stats);
            native_bluetooth_stats[2]=bt.baud;native_bluetooth_stats[3]=stats.tx_bytes;native_bluetooth_stats[4]=stats.rx_bytes;
            native_bluetooth_stats[5]=bt.geni.stats.interrupts;native_bluetooth_stats[6]=stats.timeouts;native_bluetooth_stats[7]=stats.clock_sleeps;
            native_bluetooth_stats[8]=bt.domain.slot;native_bluetooth_stats[9]=bt.domain.bank;
            native_bluetooth_stats[20]=(unsigned)bt.powered|((unsigned)bt.gated<<1)|((unsigned)bt.clocked<<2);
            native_bluetooth_stats[21]=sheng_wcn_power_owners();
            for(unsigned i=0;i<4;i++)native_bluetooth_stats[22+i]=bt.geni.fault_irq[i];
            native_bluetooth_stats[26]=stats.malformed;native_bluetooth_stats[27]=stats.unmatched_events;
            native_bluetooth_stats[28]=bt.geni.stats.rx_dma;native_bluetooth_stats[29]=bt.geni.stats.tx_dma;
            native_bluetooth_stats[15]=bt.geni.stats.line_errors;native_bluetooth_stats[16]=bt.geni.stats.dma_errors;
            native_bluetooth_ibs[0]=stats.wake_ind;native_bluetooth_ibs[1]=stats.wake_ack;native_bluetooth_ibs[2]=stats.sleep_ind;
            native_bluetooth_ibs[3]=stats.clock_reverts;native_bluetooth_ibs[4]=stats.tx_refused;
            native_bluetooth_ibs[6]=bt.geni.stats.cancel_timeouts;
            static_assert(QBT_DISCOVERY_COMMANDS == 5, "Update the discovery log ABI");
            for (unsigned i=0;i<QBT_DISCOVERY_COMMANDS;i++) {
                native_bluetooth_discovery[i*3]=stats.discovery.sent[i];
                native_bluetooth_discovery[i*3+1]=stats.discovery.replied[i];
                native_bluetooth_discovery[i*3+2]=stats.discovery.status[i];
            }
            native_bluetooth_discovery[15]=stats.discovery.inquiry_results;
            native_bluetooth_discovery[16]=stats.discovery.le_reports;
            native_bluetooth_discovery[17]=stats.discovery.le_extended_reports;
            health=t+1000000000ULL;
        }
        uint64_t deadline=bt.powered?qbt_deadline(bt.core):UINT64_MAX;
        uint64_t geni=bt.powered && !bt.gated?qbt_geni_deadline(&bt.geni):UINT64_MAX;
        if(geni<deadline)deadline=geni;if(health<deadline)deadline=health;if(closeAt && closeAt<deadline)deadline=closeAt;
        if(!deadline){thread_yield_to_preemption();continue;}
        waitUntil(nullptr,deadline);
    }
}
extern "C" void sheng_bt_sleep_quiesce(void);
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
IOReturn btSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    switch (message) {
    case kIOMessageSystemWillSleep:
        sheng_bt_sleep_quiesce();
        break;
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemHasPoweredOn:
        __atomic_store_n(&bt.sleep_requested, 0u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&bt.started, __ATOMIC_ACQUIRE)) wake(nullptr);
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}
#endif
}
extern "C" void sheng_bt_sleep_quiesce(void) {
#if defined(NX729J_WCN) && NX729J_WCN
    // NX requires platform-sleep=0. Never enqueue the tablet's forced
    // clock stop or park a worker without a qualified RX wake source.
    return;
#else
    if (!__atomic_load_n(&bt.started, __ATOMIC_ACQUIRE)) return;
    const uint32_t already = __atomic_exchange_n(&bt.sleep_requested, 1u, __ATOMIC_ACQ_REL);
    const uint32_t seq = already ? __atomic_load_n(&bt.sleep_seq, __ATOMIC_ACQUIRE)
                                 : __atomic_add_fetch(&bt.sleep_seq, 1u, __ATOMIC_ACQ_REL);
    wake(nullptr);
    for (unsigned i = 0; i < 60u; ++i) {
        if ((int32_t)(__atomic_load_n(&bt.sleep_acked, __ATOMIC_ACQUIRE) - seq) >= 0) break;
        IOSleep(5);
    }
#endif
}
extern "C" size_t sheng_bluetooth_hci_dump(char *out, size_t capacity, uint64_t *cursor) {
    return bt_hci_dump(__atomic_load_n(&hci_trace, __ATOMIC_ACQUIRE), out, capacity, cursor);
}
extern "C" void sheng_bt_set_awdl_coex(int active) {
    __atomic_store_n(&bt.awdl_coex_want, active ? 1u : 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&bt.started, __ATOMIC_ACQUIRE)) wake(nullptr);
}
struct proc;
extern "C" {
void proc_iterate(unsigned,int (*)(struct proc *,void *),void *,int (*)(struct proc *,void *),void *);
int proc_pid(struct proc *);
}
int processSeen(struct proc *process,void *found) {
    static const char *const names[]={"bluetoothd","BlueTool"};
    const char *name=proc_best_name(process);
    for(unsigned i=0;name && i<2;i++)if(!strcmp(name,names[i]))static_cast<int *>(found)[i]=proc_pid(process);
    return 0;
}
[[maybe_unused]] void processWatch(void *,wait_result_t) {
    thread_set_thread_name(current_thread(),"sheng-bluetooth-procs");
    for(;;) {
        int found[2]={0,0};
        proc_iterate(1u|4u,processSeen,found,nullptr,nullptr);
        for(unsigned i=0;i<2;i++) {
            if(found[i] && (uint32_t)found[i]!=native_bluetooth_processes[i*2])native_bluetooth_processes[i*2+1]=native_bluetooth_processes[i*2+1]+1;
            native_bluetooth_processes[i*2]=(uint32_t)found[i];
        }
        IOSleep(2000);
    }
}
#if defined(NX729J_WCN) && NX729J_WCN && defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
extern "C" bool nx_adsp_qup_live(bool);
namespace {
// A separate executor, not a Bluetooth power state. No MAC publication,
// TTY, UART access, DMA, IRQ attachment or WCN votes. Only after
// verifying all files, inspect five CFG words and the UART14 GIC route.
bool nxBtReady();

struct NxBtPins {
    enum State { Skipped, Unmapped, Invalid, Changed, Stable } state;
    uint32_t cfg[5];
    unsigned egpio, claimed, unknown;

    template<class Read> void sample(Read read) {
        constexpr unsigned pins[] = {76, 77, 78, 79, 81};
        uint32_t first[5], second[5];
        if (!nxBtReady()) { state = Changed; return; }
        for (unsigned i = 0; i < 5; ++i) first[i] = read(pins[i]);
        barrier();
        if (!nxBtReady()) { state = Changed; return; }
        for (unsigned i = 0; i < 5; ++i) second[i] = read(pins[i]);
        if (!nxBtReady()) { state = Changed; return; }
        for (unsigned i = 0; i < 5; ++i) {
            if (first[i] != second[i]) { state = Changed; return; }
            if (first[i] == UINT32_MAX) { state = Invalid; return; }
        }
        // Linux pinctrl-sm8550.c PINGROUP and msm_pinmux_set_mux.
        // Only a shared pad with EGPIO_PRESENT and EGPIO_ENABLE set
        // indicates a TLMM claim. Preserve every bit even if unfamiliar.
        constexpr unsigned present = 1u << 11, enable = 1u << 12, strong = 1u << 13;
        for (unsigned i = 0; i < 5; ++i) {
            cfg[i] = first[i];
            const unsigned share = first[i] & (present | enable);
            // SM8550 bit 13 only makes sense with bias pull-up (bits 1:0 = 3).
            if ((first[i] & ~(0x3ffu | present | enable | strong)) || share == enable ||
                ((first[i] & strong) && (first[i] & 3u) != 3u))
                unknown |= 1u << i;
            else if (share == present) egpio |= 1u << i;
            else if (share == (present | enable)) claimed |= 1u << i;
        }
        state = Stable;
    }

    void capture() {
        // Same 16 KiB-aligned base as the wifi=1 observer. End at the
        // last byte of GPIO81 CFG. GPIO80 (WLAN_EN) is never sampled.
        constexpr unsigned stride = 0x1000, span = (81 - 76) * stride + sizeof(uint32_t);
        state = Unmapped;
        IODeviceMemory *memory = IODeviceMemory::withRange(0xf100000 + 76 * stride, span);
        if (!memory) return;
        IOMemoryMap *mapping = memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
        memory->release();
        if (!mapping) return;
        const auto address = mapping->getVirtualAddress();
        if (address && !(address & 3u) && mapping->getLength() >= span) {
            const auto *base = reinterpret_cast<const volatile uint32_t *>(address);
            sample([&](unsigned pin) { return base[(pin - 76) * stride / sizeof(uint32_t)]; });
        }
        mapping->release();
    }

    bool unchanged() const {
        NxBtPins end{};
        end.capture();
        if (state != Stable || end.state != Stable) return false;
        for (unsigned i = 0; i < 5; ++i) if (cfg[i] != end.cfg[i]) return false;
        return true;
    }

    int format(char *text, unsigned size) const {
        if (state != Stable)
            return snprintf(text, size, " pins=%s", state == Skipped ? "skipped" :
                state == Unmapped ? "unmapped" : state == Changed ? "changed" : "invalid");
        return snprintf(text, size,
            " pins=stable cfg76=%08x cfg77=%08x cfg78=%08x cfg79=%08x cfg81=%08x"
            " egpio=%02x claimed=%02x unknown=%02x",
            cfg[0], cfg[1], cfg[2], cfg[3], cfg[4], egpio, claimed, unknown);
    }
};

struct NxBtAudit {
    enum : uint32_t { Idle, Running, Done };
    uint32_t state;
    unsigned source, files;
    int check, error;
    NxBtPins pins;
    unsigned irqFlags;
    bool irqValid, staged;
    nx_bt::UartClock clocks;
} nxAudit{};

// Private mount only. Bound further reads, never cancel an in-flight UFS
// transaction. Keep the async thread off the sysctl and probe locks.
struct NxBtBudget {
    FatRead read;
    void *context;
    uint64_t deadline;
    unsigned remaining;
    bool expired;
    static int limited(void *opaque, uint64_t offset, void *out, size_t bytes) {
        auto &b = *static_cast<NxBtBudget *>(opaque);
        if (nxAudit.staged && !nx_adsp_qup_live(false)) return EBUSY;
        if (!b.remaining || nowNs(nullptr) >= b.deadline) {
            b.expired = true;
            return EIO;
        }
        --b.remaining;
        return b.read(b.context, offset, out, bytes);
    }
};

bool nxBtReady() {
    return (!nxAudit.staged || nx_adsp_qup_live(false)) &&
           native_gpu_addon_stage >= 1 && native_wifi_stats[0] == 17 &&
           native_wifi_stats[15] == 0x110717cb && native_wifi_mhi[0] == 21 &&
           sheng_wcn_power_owners() == (1u << SHENG_WCN_WLAN);
}

// Map only the GCC ranges for the observed branches and votes. Do not
// map the QUP serial block as a way to find out if it has a clock.
struct NxBtClockWindow {
    IOMemoryMap *map = nullptr;
    const volatile uint32_t *base = nullptr;
    unsigned first = 0, bytes = 0;
    NxBtClockWindow() = default;
    NxBtClockWindow(const NxBtClockWindow &) = delete;
    NxBtClockWindow &operator=(const NxBtClockWindow &) = delete;
    ~NxBtClockWindow() { if (map) map->release(); }
    bool open(unsigned off, unsigned length) {
        IODeviceMemory *m = IODeviceMemory::withRange(0x100000u+off, length);
        if (!m) return false;
        map = m->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
        m->release();
        if (!map || map->getLength() < length) return false;
        const auto address = map->getVirtualAddress();
        if (!address || (address & 3u)) return false;
        first = off;
        bytes = length;
        base = reinterpret_cast<const volatile uint32_t *>(address);
        return true;
    }
    uint32_t read(unsigned off) const {
        if (!base || (off & 3u) || off < first || off-first >= bytes) return UINT32_MAX;
        return base[(off-first)/4];
    }
};

void nxBtClocks() {
    using Clock = nx_bt::UartClock;
    NxBtClockWindow serial, shared, votes;
    auto &result = nxAudit.clocks;
    if (nxAudit.pins.unknown || nxAudit.pins.egpio || !nxAudit.irqValid ||
        (nxAudit.irqFlags & 0x2f) != 0x20 || !nxBtReady()) return;
    if (!serial.open(0x1e000,0x778) || !shared.open(0x23000,0x3d8) || !votes.open(0x52000,0x1c)) {
        result.state = Clock::Unmapped;
        return;
    }
    if (!nxBtReady()) return;
    bool interrupted = false;
    result.sample([&](unsigned offset) {
        if (interrupted) return uint32_t(UINT32_MAX);
        return offset >= 0x52000 ? votes.read(offset) :
               offset >= 0x23000 ? shared.read(offset) : serial.read(offset);
    }, [&]() { barrier(); interrupted = !nxBtReady(); });
    uint32_t flags = 0;
    if (interrupted || !nxBtReady() || armcpu_nx_uart14_irq(&flags) ||
        flags != nxAudit.irqFlags || !nxBtReady()) {
        result = {};
        result.state = Clock::Changed;
    } else if (result.state == Clock::Stable && !nxAudit.pins.unchanged()) {
        // Both TLMM passes may have agreed before the GCC snapshot yet
        // become obsolete during it. Do not publish a mixed tuple.
        nxAudit.pins = {};
        nxAudit.pins.state = NxBtPins::Changed;
        nxAudit.irqValid = false;
        result = {};
    }
}

int nxBtVerify() {
    if (!nxBtReady()) return EBUSY;
    IORegistryEntry *node = IORegistryEntry::fromPath("/arm-io/bluetooth", gIODTPlane);
    nxAudit.source = unsigned(nxTransport(node));
    if (node) node->release();
    if (nxAudit.source == nx_bt::Transport::Invalid) return ENODEV;
    NxBtStorage storage{};
    const uint64_t deadline = nowNs(nullptr) + 5000000000ULL;
    int result = nx_bt_storage_open(&storage);
    if (!result && (!storage.volume || !storage.volume->read)) result = EIO;
    if (!result) {
        auto &v = *storage.volume;
        NxBtBudget budget{v.read, v.context, deadline, 2048, false};
        v.read = NxBtBudget::limited;
        v.context = &budget;
        nxAudit.check = nx_bt_inventory(&v, storage.hash, storage.scratch, storage.capacity, &nxAudit.files);
        v.read = budget.read;
        v.context = budget.context;
        if (budget.expired || nowNs(nullptr) >= deadline) result = ETIMEDOUT;
        else if (nxAudit.check != NxBtOk) result = EIO;
    }
    nx_bt_storage_close(&storage);
    return result;
}

void nxBtAudit(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nx729j-bt-audit");
    nxAudit.check = -1;
    nxAudit.error = nxBtVerify();
    if (nxAudit.staged && !nxBtReady()) nxAudit.error = EBUSY;
    if (!nxAudit.error && nxAudit.check == NxBtOk && nxAudit.files == 46 && nxBtReady()) {
        nxAudit.pins.capture();
        uint32_t flags = 0;
        if (nxAudit.pins.state == NxBtPins::Stable && nxBtReady() &&
            !armcpu_nx_uart14_irq(&flags) && flags < 128 && nxBtReady()) {
            nxAudit.irqFlags = flags;
            nxAudit.irqValid = true;
            nxBtClocks();
        }
    }
    if (nxAudit.staged && !nxBtReady()) {
        nxAudit.error = EBUSY;
        nxAudit.pins = {};
        nxAudit.irqValid = false;
        nxAudit.clocks = {};
    }
    __atomic_store_n(&nxAudit.state, NxBtAudit::Done, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
}

// This is a prerequisite, never a grant. The QUP worker checks the pins,
// branch, dispatcher, protocol, DMA and IRQ again under its own lease.
extern "C" bool nx_bt_qup_ready() {
    if (__atomic_load_n(&nxAudit.state,__ATOMIC_ACQUIRE)!=NxBtAudit::Done) return false;
    const auto &a=nxAudit;
    return a.staged && !a.error && a.files==46 && a.check==NxBtOk &&
           a.pins.state==NxBtPins::Stable && !a.pins.unknown && !a.pins.egpio &&
           a.irqValid && a.irqFlags==0x60 && a.clocks.state==nx_bt::UartClock::Stable &&
           !a.clocks.updating && !a.clocks.dfs && !(a.clocks.votes&(1u<<10)) &&
           (a.clocks.off&(1u<<10)) && nxBtReady();
}

extern "C" int nx_bt_audit_snapshot(char *text, unsigned capacity) {
    if (!text || capacity < 2) return -EINVAL;
    text[0] = 0;
    const auto state = __atomic_load_n(&nxAudit.state, __ATOMIC_ACQUIRE);
    if (state == NxBtAudit::Idle) return -ENOENT;
    // Once Done, the sole writer has published an immutable result.
    const int n = state == NxBtAudit::Running ?
        snprintf(text, capacity, "bt: state=running radio=untouched") :
        snprintf(text, capacity, "bt: state=done transport=%u files=%u check=%d errno=%d radio=untouched",
                 nxAudit.source, nxAudit.files, nxAudit.check, nxAudit.error);
    if (n <= 0 || unsigned(n) >= capacity) return -EOVERFLOW;
    if (state == NxBtAudit::Running) return n;
    const int added = nxAudit.pins.format(text + n, capacity - unsigned(n));
    if (added <= 0 || unsigned(added) >= capacity - unsigned(n)) {
        text[0] = 0;
        return -EOVERFLOW;
    }
    const int offset = n + added;
    const int irq = nxAudit.irqValid ?
        snprintf(text + offset, capacity - unsigned(offset), " irq493=%02x", nxAudit.irqFlags) :
        snprintf(text + offset, capacity - unsigned(offset), " irq493=na");
    if (irq <= 0 || unsigned(irq) >= capacity - unsigned(offset)) { text[0] = 0; return -EOVERFLOW; }
    const auto &c = nxAudit.clocks;
    const unsigned pos = unsigned(offset+irq);
    const int clocks = c.state == nx_bt::UartClock::Stable ?
        snprintf(text+pos, capacity-pos,
                 " gcc=stable votes=%03x off=%03x pll=%u dfs=%u update=%u source=%u cfg=%06x hwcg=%u",
                 c.votes,c.off,unsigned(c.pllVote),unsigned(c.dfs),unsigned(c.updating),c.source,c.cfg,c.hwcg) :
        snprintf(text+pos, capacity-pos, " gcc=%s", c.name());
    if (clocks <= 0 || unsigned(clocks) >= capacity-pos) { text[0] = 0; return -EOVERFLOW; }
    return int(pos)+clocks;
}

extern "C" int nx_bt_audit_status(char *text, unsigned capacity) {
    if (!text || capacity < 256) return -EINVAL;
    auto exact = [](const char *name, char digit) {
        char buf[3] = {};
        return PE_parse_boot_arg_str(name, buf, sizeof buf) && buf[0] == digit && !buf[1];
    };
    char radio[3] = {};
    const bool staged = exact("adsp", '2');
    if ((PE_parse_boot_arg_str("bluetooth", radio, sizeof radio) && (staged || radio[0] != '0' || radio[1])) ||
        !exact("wifi", '5') || !exact("nx-wcn-power", '1') || !exact("nx-dma", '1') ||
        (staged ? !exact("nx-co", '1') : !exact("adsp", '0')) ||
        !exact("platform-sleep", '0') || !exact("native-ufs-root", '1'))
        return -ENOTSUP;
    if (__atomic_load_n(&nxAudit.state, __ATOMIC_ACQUIRE) != NxBtAudit::Idle)
        return nx_bt_audit_snapshot(text, capacity);
    if (native_gpu_addon_stage < 1 || native_wifi_stats[0] != 17 || native_wifi_mhi[0] != 21)
        return -EBUSY;
    // A busy ADSP start must not consume this boot's only inventory.
    if (staged && !nx_adsp_qup_live(true)) return -EBUSY;
    uint32_t idle = NxBtAudit::Idle;
    if (__atomic_compare_exchange_n(&nxAudit.state, &idle, NxBtAudit::Running, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        nxAudit.staged = staged;
        thread_t thread = nullptr;
        if (kernel_thread_start(nxBtAudit, nullptr, &thread) == KERN_SUCCESS)
            thread_deallocate(thread);
        else {
            nxAudit.check = -1;
            nxAudit.error = EAGAIN;
            __atomic_store_n(&nxAudit.state, NxBtAudit::Done, __ATOMIC_RELEASE);
        }
    }
    return nx_bt_audit_snapshot(text, capacity);
}
#endif
extern "C" void sheng_bluetooth_probe(void) {
    unsigned enabled=0;
    if(!PE_parse_boot_argn("bluetooth",&enabled,sizeof(enabled)) || !enabled)return;
#if defined(NX729J_WCN) && NX729J_WCN
    // No NX729J controller bring-up yet. Stop before publishing an address or
    // starting the sheng worker, which configures DMA before voting for power.
    // The manual audit reads TLMM configuration separately, after verification.
    native_bluetooth_stats[1]=(uint64_t)(int64_t)-ENOTSUP;
    native_bluetooth_stats[0]=3;
#else
    uint32_t expected=0;if(!__atomic_compare_exchange_n(&bt.started,&expected,1u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
    native_bluetooth_stats[0]=1;
    if(!address()){native_bluetooth_stats[0]=3;native_bluetooth_stats[1]=(uint64_t)(int64_t)-ENOENT;return;}
    PE_parse_boot_argn("log-bluetooth",&bt.log,sizeof(bt.log));
    if(bt.log>=2)native_bluetooth_boot_text=static_cast<char *>(IOMallocData(8192));
    thread_t thread=nullptr;
    if(kernel_thread_start(worker,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);
    else native_bluetooth_stats[0]=3;
    if(bt.log>=2 && kernel_thread_start(processWatch,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);
#endif
}
