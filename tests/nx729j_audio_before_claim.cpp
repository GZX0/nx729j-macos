// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic read-only TLMM pages. Compile the actual board entry point.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned profileType,checks,loseAt,attempts,mapped;
static bool grant;
static int native_audio_stats[16],native_mic_stats[16];
static void *gAudioStorage;
static bool PE_parse_boot_arg_str(const char *key,char *out,unsigned size) {
    const char *value="0";
    if (!strcmp(key,"buttons") || !strcmp(key,"nx-touch")) value="2";
    if (!strcmp(key,"nx-panel")) value="4";
    if (!strcmp(key,"wifi")) value="5";
    if (!strcmp(key,"nx-dma") || !strcmp(key,"nx-wcn-power") || !strcmp(key,"native-ufs-root")) value="1";
    if (!strcmp(key,"nx-co") && profileType) value="1";
    if (!strcmp(key,"adsp") && profileType) value=profileType==2?"20":"2";
    if (!strcmp(key,"audio") && profileType==3) value="1";
    snprintf(out,size,"%s",value);
    return true;
}
#include "../package/NxAudio.h"
#define NX_BEFORE_CLAIM_TEST 1
#define NX_RUNTIME_PADS_TEST 1
#include "../package/NxBeforeClaim.h"
static bool ready() { return grant && (!loseAt || ++checks<loseAt); }
extern "C" int nx_adsp_before_claim(char *s,unsigned n,nx_before_claim::Reader fn) {
    ++attempts;
    if (!grant) return -EBUSY;
    return fn(s,n,ready);
}
static bool live;
static unsigned postCalls;
static bool runtimeReady() { return live && (!loseAt || ++checks<loseAt); }
extern "C" int nx_adsp_observe_pads(char *s,unsigned n,nx_before_claim::Reader fn) {
    ++postCalls;
    if (!live) return -EBUSY;
    return fn(s,n,runtimeReady);
}
enum { PAGE_SIZE=16384,kIOMapInhibitCache=1,kIOMapReadOnly=2 };
struct Mapping { unsigned getLength() const {return PAGE_SIZE;} };
struct Region { Mapping *keep; uintptr_t va; };
static bool mapRegion(uint64_t pa,unsigned n,Region &r,int flags) {
    static Mapping mapping;
    static uint32_t pages[5][2]{};
    assert(n==8 && flags==3 && mapped<5);
    const auto &pin=nx_audio::pins[mapped];
    assert(pa==0xf100000ull+0x1000ull*pin.gpio);
    pages[mapped][0]=pin.output?0x200:0;
    r={&mapping,reinterpret_cast<uintptr_t>(pages[mapped++])};
    return true;
}
#include "audio_reader.inc"
int main() {
    char text[512];
    const auto run=[&]() {
        text[0]='!';
        checks=mapped=attempts=0;
        const int rc=nx_audio_status(text,sizeof text);
        if (rc<0) assert(!*text);
        return rc;
    };
    assert(run()>0 && !attempts && mapped==5);
    profileType=1;
    assert(run()==-EBUSY && attempts==1 && !mapped);
    grant=true;
    assert(run()>0 && attempts==1 && mapped==5 && strstr(text,"AUDIO st=stable"));
    native_audio_stats[0]=1;assert(run()==-EBUSY && !mapped);native_audio_stats[0]=0;
    native_mic_stats[0]=1;assert(run()==-EBUSY && !mapped);native_mic_stats[0]=0;
    gAudioStorage=text;assert(run()==-EBUSY && !mapped);gAudioStorage=nullptr;
    for (loseAt=1;loseAt<=37;++loseAt) assert(run()==-EBUSY && checks==loseAt);
    grant=false; live=true; loseAt=postCalls=0;
    assert(run()>0 && attempts==1 && postCalls==1 && mapped==5 && strstr(text,"AUDIO st=stable"));
    native_audio_stats[0]=1;assert(run()==-EBUSY && !mapped);native_audio_stats[0]=0;
    native_mic_stats[0]=1;assert(run()==-EBUSY && !mapped);native_mic_stats[0]=0;
    gAudioStorage=text;assert(run()==-EBUSY && !mapped);gAudioStorage=nullptr;
    for (loseAt=1;loseAt<=37;++loseAt) assert(run()==-EBUSY && checks==loseAt);
    loseAt=0;
    postCalls=0;
    for (profileType=2;profileType<=3;++profileType)
        assert(run()==-ENOTSUP && !attempts && !mapped && !postCalls);
}
