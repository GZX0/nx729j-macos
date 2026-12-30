// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run from the logged-in desktop account on macOS. No camera, recording,
// screen capture, user media, display mode changes or HID attachment.
// clang -fobjc-arc nx729j-av-check.m -o avcheck -framework Foundation -framework CoreAudio \
//   -framework CoreGraphics -framework Metal -framework VideoToolbox -framework IOKit -framework CoreFoundation -framework CoreMedia
#import <Foundation/Foundation.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOKit/ps/IOPowerSources.h>
#import <Metal/Metal.h>
#import <VideoToolbox/VideoToolbox.h>
#include <unistd.h>

static int audio(AudioObjectID id, AudioObjectPropertySelector key, AudioObjectPropertyScope scope,
                 void *buf, UInt32 n) {
    AudioObjectPropertyAddress address={key,scope,kAudioObjectPropertyElementMain};
    UInt32 size=n;
    return AudioObjectGetPropertyData(id,&address,0,NULL,&size,buf)==noErr && size==n;
}

static void endpoints(void) {
    const AudioObjectPropertyScope global=kAudioObjectPropertyScopeGlobal;
    AudioObjectPropertyAddress address={kAudioHardwarePropertyDevices,global,kAudioObjectPropertyElementMain};
    AudioDeviceID devs[128]={0},in=0,out=0;
    UInt32 bytes=sizeof(devs);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject,&address,0,NULL,&bytes,devs)!=noErr ||
        bytes>sizeof(devs) || bytes%sizeof(*devs)) { puts("audio status=unavailable"); return; }
    const unsigned count=bytes/sizeof(*devs);
    int primaryIn=audio(kAudioObjectSystemObject,kAudioHardwarePropertyDefaultInputDevice,global,&in,sizeof(in));
    int primaryOut=audio(kAudioObjectSystemObject,kAudioHardwarePropertyDefaultOutputDevice,global,&out,sizeof(out));
    unsigned builtin=0,inputs=0,outputs=0,unknown=0,virtuals=0,aggregate=0,other=0;
    int defaultInBuiltIn=0,defaultOutBuiltIn=0;
    const AudioObjectPropertyScope scopes[]={kAudioDevicePropertyScopeInput,kAudioDevicePropertyScopeOutput};
    for (unsigned i=0;i<count;++i) {
        UInt32 type=0;
        if (!audio(devs[i],kAudioDevicePropertyTransportType,global,&type,sizeof(type))) {++unknown; continue;}
        if (type==kAudioDeviceTransportTypeVirtual) {++virtuals;continue;}
        if (type==kAudioDeviceTransportTypeAggregate) {++aggregate;continue;}
        if (type!=kAudioDeviceTransportTypeBuiltIn) {
            ++other;
            printf("audio other_transport=%08x\n",(unsigned)type);
            continue;
        }
        ++builtin;
        if (primaryIn && devs[i]==in) defaultInBuiltIn=1;
        if (primaryOut && devs[i]==out) defaultOutBuiltIn=1;
        for (unsigned j=0;j<2;++j) {
            AudioObjectPropertyAddress streams={kAudioDevicePropertyStreams,scopes[j],kAudioObjectPropertyElementMain};
            UInt32 size=0;
            if (AudioObjectGetPropertyDataSize(devs[i],&streams,0,NULL,&size)!=noErr ||
                size%sizeof(AudioStreamID)) {++unknown;continue;}
            if (size) {if (j) ++outputs; else ++inputs;}
        }
    }
    printf("audio devices=%u builtin=%u input_devices=%u output_devices=%u default_in=%d default_out=%d unknown=%u\n",
           count,builtin,inputs,outputs,primaryIn?!!in:-1,primaryOut?!!out:-1,unknown);
    printf("transport virtual=%u aggregate=%u other=%u builtin_default_in=%d builtin_default_out=%d\n",
           virtuals,aggregate,other,defaultInBuiltIn,defaultOutBuiltIn);
}

static void screen(void) {
    CGDirectDisplayID panel=CGMainDisplayID();
    CGDisplayModeRef active=CGDisplayCopyDisplayMode(panel);
    if (!active) {puts("display status=unavailable");return;}
    uint32_t n=0;
    CGError err=CGGetOnlineDisplayList(0,NULL,&n);
    const size_t pw=CGDisplayModeGetPixelWidth(active),ph=CGDisplayModeGetPixelHeight(active);
    const NSDictionary *options=@{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes:@YES};
    CFArrayRef modes=CGDisplayCopyAllDisplayModes(panel,(__bridge CFDictionaryRef)options);
    int native120=-1;
    double maximum=0;
    if (modes) {
        native120=0;
        for (CFIndex i=0;i<CFArrayGetCount(modes);++i) {
            CGDisplayModeRef mode=(CGDisplayModeRef)CFArrayGetValueAtIndex(modes,i);
            if (CGDisplayModeGetPixelWidth(mode)!=2480 || CGDisplayModeGetPixelHeight(mode)!=1116) continue;
            double hz=CGDisplayModeGetRefreshRate(mode);
            if (hz>maximum) maximum=hz;
            if (hz>=119 && hz<=121) native120=1;
        }
        CFRelease(modes);
    }
    printf("display online=%d points=%zux%zu pixels=%zux%zu mode_hz=%.3f native_max_hz=%.3f native120=%d\n",
           err?-1:(int)n,CGDisplayModeGetWidth(active),CGDisplayModeGetHeight(active),pw,ph,
           CGDisplayModeGetRefreshRate(active),maximum,native120);
    CGDisplayModeRelease(active);
    id<MTLDevice> dev=MTLCreateSystemDefaultDevice();
    if (!dev) {puts("metal device=0");return;}
    printf("metal device=1 unified=%d max_group=%lu memory_mb=%llu\n",dev.hasUnifiedMemory,
           (unsigned long)dev.maxThreadsPerThreadgroup.width,
           (unsigned long long)(dev.recommendedMaxWorkingSetSize>>20));
}

static void codecs(void) {
    // Query advertised support only. An advertised decoder or encoder
    // still needs a hardware-only session and a real frame round trip.
    const CMVideoCodecType types[]={kCMVideoCodecType_H264,kCMVideoCodecType_HEVC,kCMVideoCodecType_AV1};
    const char *names[]={"avc","hevc","av1"};
    CFArrayRef encoders=NULL;
    const OSStatus rc=VTCopyVideoEncoderList(NULL,&encoders);
    for (unsigned i=0;i<3;i++) {
        int hardware=0,unknown=0,matching=0;
        if (rc==noErr && encoders) {
            for (NSDictionary *entry in (__bridge NSArray *)encoders) {
                NSNumber *codec=entry[(__bridge NSString *)kVTVideoEncoderList_CodecType];
                if (codec.unsignedIntValue!=types[i]) continue;
                ++matching;
                NSNumber *flag=entry[(__bridge NSString *)kVTVideoEncoderList_IsHardwareAccelerated];
                if (!flag) ++unknown;
                else if (flag.boolValue) ++hardware;
            }
        } else hardware=unknown=matching=-1;
        printf("codec=%s decode_hw_advertised=%d encoders=%d encode_hw_advertised=%d unspecified=%d\n",
               names[i],!!VTIsHardwareDecodeSupported(types[i]),matching,hardware,unknown);
    }
    if (encoders) CFRelease(encoders);
}

// Do not submit any frame or fall back to a software encoder.
static void requiredEncoder(void) {
    NSDictionary *spec=@{(__bridge NSString *)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder:@YES};
    const CMVideoCodecType types[]={kCMVideoCodecType_H264,kCMVideoCodecType_HEVC,kCMVideoCodecType_AV1};
    const char *names[]={"avc","hevc","av1"};
    for (unsigned i=0;i<3;++i) @autoreleasepool {
        VTCompressionSessionRef session=NULL;
        OSStatus rc=VTCompressionSessionCreate(NULL,1280,720,types[i],(__bridge CFDictionaryRef)spec,
                                               NULL,NULL,NULL,NULL,&session);
        int usingHardware=-1;
        if (rc==noErr && session) {
            CFTypeRef active=NULL;
            if (VTSessionCopyProperty(session,kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
                                      NULL,&active)==noErr && active && CFGetTypeID(active)==CFBooleanGetTypeID())
                usingHardware=CFBooleanGetValue((CFBooleanRef)active);
            if (active) CFRelease(active);
        }
        printf("codec=%s hardware_required_rc=%d active=%d\n",names[i],(int)rc,usingHardware);
        if (session) {
            VTCompressionSessionInvalidate(session);
            CFRelease(session);
        }
    }
}

// Decoder configuration records for a single 1280x720, 30 Hz, 8-bit
// YUV420 solid grey frame, generated with x264, x265 and SVT-AV1. The
// reference MP4s decoded independently. No frame is submitted here.
// The optional control checks format acceptance only if a required
// hardware session fails. It must never count as hardware support.
static void requiredDecoder(void) {
    static const uint8_t avc[]={
        0x01,0x64,0x00,0x1f,0xff,0xe1,0x00,0x19,0x67,0x64,0x00,0x1f,0xac,0xd9,0x40,0x50,
        0x05,0xba,0x10,0x00,0x00,0x03,0x00,0x10,0x00,0x00,0x03,0x03,0xc0,0xf1,0x83,0x19,
        0x60,0x01,0x00,0x04,0x68,0xef,0x8f,0xcb,0xfd,0xf8,0xf8,0x00
    };
    static const uint8_t hevc[]={
        0x01,0x01,0x60,0x00,0x00,0x00,0x90,0x00,0x00,0x00,0x00,0x00,0x5d,0xf0,0x00,0xfc,
        0xfd,0xf8,0xf8,0x00,0x00,0x0f,0x03,0x20,0x00,0x01,0x00,0x18,0x40,0x01,0x0c,0x01,
        0xff,0xff,0x01,0x60,0x00,0x00,0x03,0x00,0x90,0x00,0x00,0x03,0x00,0x00,0x03,0x00,
        0x5d,0x95,0x94,0x09,0x21,0x00,0x01,0x00,0x2a,0x42,0x01,0x01,0x01,0x60,0x00,0x00,
        0x03,0x00,0x90,0x00,0x00,0x03,0x00,0x00,0x03,0x00,0x5d,0xa0,0x02,0x80,0x80,0x2d,
        0x16,0x59,0x59,0x52,0x93,0x0b,0x9a,0x02,0x00,0x00,0x03,0x00,0x02,0x00,0x00,0x03,
        0x00,0x3c,0x10,0x22,0x00,0x01,0x00,0x06,0x44,0x01,0xc0,0x73,0xc0,0x89
    };
    static const uint8_t av1[]={
        0x81,0x05,0x0c,0x00,0x0a,0x0c,0x02,0x00,0x00,0x2d,0x2a,0x67,0xfd,0x9e,0x01,0x7c,
        0x00,0x20
    };
    const struct {const char *name; CMVideoCodecType type; NSString *__unsafe_unretained atom;
                  const uint8_t *bytes; size_t count;} configs[]={
        {"avc",kCMVideoCodecType_H264,@"avcC",avc,sizeof avc},
        {"hevc",kCMVideoCodecType_HEVC,@"hvcC",hevc,sizeof hevc},
        {"av1",kCMVideoCodecType_AV1,@"av1C",av1,sizeof av1}
    };
    NSDictionary *required=@{(__bridge NSString *)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder:@YES};
    for (unsigned i=0;i<3;++i) @autoreleasepool {
        NSData *atom=[NSData dataWithBytes:configs[i].bytes length:configs[i].count];
        NSDictionary *extensions=@{(__bridge NSString *)kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms:
                                      @{configs[i].atom:atom}};
        CMVideoFormatDescriptionRef fmt=NULL;
        OSStatus desc=CMVideoFormatDescriptionCreate(NULL,configs[i].type,1280,720,
                                                    (__bridge CFDictionaryRef)extensions,&fmt);
        if (desc!=noErr || !fmt) {
            printf("codec=%s decoder_format_rc=%d created=0\n",configs[i].name,(int)desc);
            if (fmt) CFRelease(fmt);
            continue;
        }
        int accepted=-1;
        for (unsigned ireq=0;ireq<2;++ireq) {
            VTDecompressionSessionRef session=NULL;
            OSStatus rc=VTDecompressionSessionCreate(NULL,fmt,ireq?NULL:(__bridge CFDictionaryRef)required,
                                                      NULL,NULL,&session);
            int ok=rc==noErr && session!=NULL,active=-1;
            if (ok) {
                CFTypeRef value=NULL;
                if (VTSessionCopyProperty(session,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
                                          NULL,&value)==noErr && value && CFGetTypeID(value)==CFBooleanGetTypeID())
                    active=CFBooleanGetValue((CFBooleanRef)value);
                if (value) CFRelease(value);
            }
            if (session) {
                VTDecompressionSessionInvalidate(session);
                CFRelease(session);
            }
            if (!ireq) {
                printf("codec=%s decoder_required_rc=%d created=%d active=%d ",configs[i].name,(int)rc,ok,active);
                if (ok) break;
            } else accepted=ok;
        }
        printf("format_control=%d\n",accepted);
        CFRelease(fmt);
    }
}

static void power(void) {
    CFTypeRef info=IOPSCopyPowerSourcesInfo();
    CFArrayRef sources=info?IOPSCopyPowerSourcesList(info):NULL;
    printf("power sources=%ld\n",sources?(long)CFArrayGetCount(sources):-1L);
    if (sources) CFRelease(sources);
    if (info) CFRelease(info);
}

int main(int argc,char **argv) {
    if (!getuid() || getuid()!=geteuid() || argc!=2) return 2;
    @autoreleasepool {
        if (!strcmp(argv[1],"audio")) endpoints();
        else if (!strcmp(argv[1],"display")) screen();
        else if (!strcmp(argv[1],"video")) codecs();
        else if (!strcmp(argv[1],"hardware")) requiredEncoder();
        else if (!strcmp(argv[1],"decoder")) requiredDecoder();
        else if (!strcmp(argv[1],"power")) power();
        else return 2;
    }
    return 0;
}
