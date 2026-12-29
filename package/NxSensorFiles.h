// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-side NX729J SSC listener candidate. The catalog is the owner's
// verified A17 sensor files, not general access to a volume or to sysfs.
// No DMA mappings, write overlay, TFTP server or device startup here.
#pragma once
#include "NxSocInfo.h"
#include "QcomFastrpcListener.h"

namespace nx_ssc {
using Sha256=int (*)(const uint8_t *,size_t,uint8_t[32]);

class Files {
    static constexpr unsigned maxJson=51;
    struct View {
        const char *name=nullptr;
        uint8_t *data=nullptr;
        uint32_t length=0;
    };
    QcomFastrpcListener listener{};
    View files[maxJson]{}, config{};
    uint8_t names[2048]{}, selectors[6][12]{};
    unsigned listed=0, count=0;
    nx_soc::Identity board{};
    bool mounted=false;
    static bool digit(char c) { return c>='0' && c<='9'; }
    static bool equal(const char *a,const char *b) { return qcom_flis_streq(a,b)!=0; }
    static bool directory(const char *p) {
        return equal(p,"/vendor/etc/sensors/config") || equal(p,"/vendor/etc/sensors/config/");
    }
    static bool earlier(const char *a,const char *b) {
        while (*a && *a==*b) { ++a; ++b; }
        return *a<*b;
    }
    static bool validName(const char *s,unsigned n) {
        if (n<6 || n>48 || !equal(s+n-5,".json")) return false;
        for (unsigned i=0;i<n-5;++i)
            if (!(s[i]>='a' && s[i]<='z') && !digit(s[i]) && s[i]!='_') return false;
        return true;
    }
    static bool verified(const nx_soc::Identity &id, const uint8_t *data, size_t length, Sha256 sha) {
        constexpr uint8_t h519[]={
            0x87,0xd1,0x0f,0xfb,0x10,0xa2,0x55,0x83,0x4d,0xae,0x35,0x8d,0x42,0x66,0x39,0x9d,
            0xdc,0x75,0x0c,0x35,0x47,0xbd,0xbe,0x86,0x6e,0x90,0x1d,0xd3,0x11,0x73,0xa1,0xda
        };
        constexpr uint8_t h536[]={
            0xd5,0x30,0x75,0x13,0x2c,0x57,0xea,0x15,0x23,0x15,0x3f,0x34,0xbb,0xd9,0x6d,0xc5,
            0x8e,0x26,0xf0,0xf5,0x27,0xcc,0xef,0x76,0x57,0x0c,0xb9,0x03,0x78,0x61,0xf2,0x42
        };
        static_assert(sizeof h519==32 && sizeof h536==32,"catalog SHA-256");
        if (!id.mtp() || !data || !sha || length!=(id.soc==519 ? 131415u : 128209u)) return false;
        uint8_t digest[32]{};
        if (sha(data,length,digest)) return false;
        const uint8_t *expected=id.soc==519 ? h519 : h536;
        for (unsigned i=0;i<32;++i) if (digest[i]!=expected[i]) return false;
        return true;
    }
    // Catalog layout is sorted basename, NUL, little endian byte count,
    // then the unmodified bytes. Only JSON files belong to the directory.
    bool parse(uint8_t *data, size_t length) {
        size_t at=0;
        const char *last=nullptr;
        while (at<length) {
            const size_t begin=at;
            while (at<length && data[at] && at-begin<=48) ++at;
            if (length-at<5 || at==begin || data[at]) return false;
            const auto *name=reinterpret_cast<const char *>(data+begin);
            const unsigned n=unsigned(at-begin);
            const unsigned bytes=qcom_flis_r32(data+at+1);
            at+=5;
            if (!bytes || bytes>16384 || bytes>length-at) return false;
            View item{name,data+at,bytes};
            at+=bytes;
            if (last && !earlier(last,name)) return false;
            last=name;
            if (equal(name,"sns_reg_config")) {
                if (config.data || bytes<11) return false;
                constexpr char version[]="version=31\n";
                for (unsigned i=0;i<sizeof version-1;++i)
                    if (item.data[i]!=uint8_t(version[i])) return false;
                config=item;
                continue;
            }
            if (count>=maxJson || !validName(name,n) || n+1>sizeof names-listed) return false;
            files[count++]=item;
            for (unsigned i=0;i<=n;++i) names[listed++]=uint8_t(name[i]);
        }
        return config.data!=nullptr;
    }
    View lookup(const char *path) {
        if (!mounted || !path) return {};
        if (equal(path,"/vendor/etc/sensors/sns_reg_config")) return config;
        constexpr const char *paths[]={
            "/sys/devices/soc0/hw_platform","/sys/devices/soc0/platform_subtype",
            "/sys/devices/soc0/platform_subtype_id","/sys/devices/soc0/platform_version",
            "/sys/devices/soc0/soc_id","/sys/devices/soc0/revision"
        };
        for (unsigned i=0;i<6;++i) if (equal(paths[i],path)) {
            unsigned n=0;
            while (n<sizeof selectors[i] && selectors[i][n]) ++n;
            return {paths[i],selectors[i],n};
        }
        constexpr char prefix[]="/vendor/etc/sensors/config/";
        for (unsigned i=0;i<sizeof prefix-1;++i) if (*path++!=prefix[i]) return {};
        for (unsigned i=0;i<count;++i) if (equal(path,files[i].name)) return files[i];
        return {};
    }
    static int read(void *ctx,const char *path,uint8_t **out,uint32_t *len) {
        const auto v=static_cast<Files *>(ctx)->lookup(path);
        *out=v.data; *len=v.length;
        return v.data ? 0 : -1;
    }
    static int stat(void *ctx,const char *path,int *dir,uint64_t *bytes) {
        auto &self=*static_cast<Files *>(ctx);
        *dir=self.mounted && directory(path);
        const auto v=self.lookup(path);
        *bytes=v.length;
        return *dir || v.data ? 0 : -1;
    }
    static int list(void *ctx,const char *path,uint8_t **out,uint32_t *len) {
        auto &self=*static_cast<Files *>(ctx);
        const bool ok=self.mounted && directory(path);
        *out=ok ? self.names : nullptr; *len=ok ? self.listed : 0;
        return ok ? 0 : -1;
    }
    static bool apart(const void *a,size_t n,const void *b,size_t m) {
        const auto x=reinterpret_cast<uintptr_t>(a), y=reinterpret_cast<uintptr_t>(b);
        return n<=UINTPTR_MAX-x && m<=UINTPTR_MAX-y && (x+n<=y || y+m<=x);
    }
    uint8_t *source=nullptr;
    size_t sourceSize=0;
public:
    Files()=default;
    Files(const Files &)=delete;
    Files &operator=(const Files &)=delete;
    // Storage stays private and unchanged for this session. No borrowed
    // pointer or handle is valid after a domain restart or identity change.
    bool mount(const nx_soc::Identity &id,uint8_t *privateData,size_t length,Sha256 digest) {
        if (mounted || !apart(this,sizeof *this,privateData,length) ||
            !verified(id,privateData,length,digest)) return false;
        if (!parse(privateData,length) || count!=(id.soc==519 ? 51u : 50u)) {
            close();
            return false;
        }
        const char *const values[]={"MTP\n","Unknown\n","0\n","65536\n",
                                    id.soc==519 ? "519\n" : "536\n",
                                    id.revision==0x10000 ? "1.0\n" : "2.0\n"};
        for (unsigned i=0;i<6;++i)
            for (unsigned j=0;values[i][j];++j) selectors[i][j]=uint8_t(values[i][j]);
        board=id;
        source=privateData; sourceSize=length;
        qcom_flis_init(&listener,read,nullptr,stat,list,nullptr,this);
        mounted=true;
        return true;
    }
    void close() {
        mounted=false;
        qcom_flis_shutdown(&listener);
        qcom_flis_init(&listener,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr);
        for (auto &f:files) f={};
        config={}; board={};
        count=listed=0;
        source=nullptr; sourceSize=0;
    }
    // Driver supplies a stable, CPU-owned copy of a completed request.
    // Never run the dispatcher against memory still owned by a DMA client.
    int32_t dispatch(const nx_soc::Identity &current,bool domainUp,
                     uint8_t *local,size_t bytes,uint32_t handle,uint32_t sc,uint32_t in,uint32_t &out) {
        out=0;
        if (!mounted || !domainUp || !current.same(board)) {
            close();
            return FLIS_AEE_EUNSUP;
        }
        if (!local || bytes<FLIS_HEAP_MIN_BYTES ||
            !apart(local,bytes,source,sourceSize) || !apart(local,bytes,this,sizeof *this))
            return FLIS_AEE_EBADPARM;
        const int32_t status=qcom_flis_dispatch_policy(&listener,local,handle,sc,in,&out,1);
        if (status) out=0;
        return status;
    }
};
} // namespace nx_ssc
