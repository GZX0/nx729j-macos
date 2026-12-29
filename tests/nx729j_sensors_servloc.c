// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the NX service locator and actual IPC framing with no ADSP.
#define NX729J_ADSP 1
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "ShengQrtr.c"

struct ShengAdspChannel { unsigned count; };
static struct ShengAdspChannel pipe0;
static uint8_t reply[1200];
static unsigned used;
static const ShengAdspClient *wire;
ShengAdspChannel *sheng_adsp_channel(const char *name,uint32_t size,uint32_t count,int initiator,
                                    const ShengAdspClient *client,void *ctx) {
    assert(!strcmp(name,"IPCRTR") && size==1200 && count==8 && !initiator && !ctx && !wire);
    wire=client;
    return &pipe0;
}
int sheng_adsp_send(ShengAdspChannel *c,const void *bytes,uint32_t length) {
    assert(c==&pipe0 && length<=sizeof reply && length>=QCOM_QRTR_HEADER);
    ++c->count;
    used=length;
    memcpy(reply,bytes,length);
    return 0;
}
static void put(uint8_t *p,unsigned v) {
    for (unsigned i=0;i<4;++i) p[i]=(uint8_t)(v>>(i*8));
}
static unsigned word(const uint8_t *p) {
    unsigned n=0;
    for (unsigned i=0;i<4;++i) n|=(unsigned)p[i]<<(i*8);
    return n;
}
int main(int argc, char **argv) {
    sheng_qrtr_start();
    assert(wire && gQrtr.local_count==1 && gQrtr.local[0].service==0x40);
    wire->state(NULL,1);
    uint8_t request[128]={0};
    put(request,1);
    put(request+4,QCOM_QRTR_HELLO);
    put(request+8,2); put(request+12,QCOM_QRTR_PORT_CTRL);
    put(request+20,4); put(request+24,1); put(request+28,QCOM_QRTR_PORT_CTRL);
    put(request+32,QCOM_QRTR_HELLO);
    wire->receive(NULL,request,36);
    assert(gQrtr.hello_received && gQrtr.remote_node==2);
    put(request+4,QCOM_QRTR_DATA); put(request+12,23); put(request+28,1);
    for (int i=1;i<argc;++i) {
        const unsigned bytes=(unsigned)strlen(argv[i]);
        assert(bytes && bytes<=64);
        uint8_t *q=request+QCOM_QRTR_HEADER;
        memset(q,0,sizeof request-QCOM_QRTR_HEADER);
        q[0]=QCOM_QMI_REQUEST; q[1]=(uint8_t)i; q[3]=0x21;
        q[5]=(uint8_t)(bytes+3); q[7]=1; q[8]=(uint8_t)bytes;
        memcpy(q+10,argv[i],bytes);
        put(request+20,bytes+10);
        used=0;
        wire->receive(NULL,request,QCOM_QRTR_HEADER+((bytes+13)&~3u));
        assert(used>32 && word(reply+4)==QCOM_QRTR_DATA && word(reply+12)==1 &&
               word(reply+24)==2 && word(reply+28)==23 && word(reply+20)<=used-32);
        QcomQmiMessage r={0};
        assert(!qcom_qmi_parse(reply+32,word(reply+20),&r));
        assert(r.message==0x21 && r.type==QCOM_QMI_RESPONSE && r.transaction==i);
        uint32_t n=0;
        const uint8_t *count=qcom_qmi_tlv(&r,0x10,&n);
        assert(count && n==2 && !count[1] && count[0]<=6);
        const uint8_t *entries=qcom_qmi_tlv(&r,0x12,&n);
        if (count[0]==0) { assert(!entries); continue; }
        assert(entries && n && count[0]==entries[0]);
        unsigned at=1;
        for (unsigned j=0;j<count[0];++j) {
            assert(at<n);
            const unsigned len=entries[at++];
            assert(len && len<=64 && at+len+9<=n);
            const uint8_t *fields=entries+at+len;
            assert(!fields[4] && !word(fields+5));
            printf("%s %.*s %u\n",argv[i],(int)len,(const char *)(entries+at),word(fields));
            at+=len+9;
        }
        assert(at==n);
    }
    assert(sheng_qrtr_servloc_answered()==(unsigned)argc-1);
    return 0;
}
