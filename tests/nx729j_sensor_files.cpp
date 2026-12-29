// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NxSensorFiles.h"

static nx_ssc::Files files;
extern "C" int nx_mount(const nx_soc::Identity *id,uint8_t *storage,size_t size,nx_ssc::Sha256 sha) {
    return files.mount(*id,storage,size,sha);
}
extern "C" void nx_close() { files.close(); }
extern "C" int32_t nx_dispatch(const nx_soc::Identity *id,int up,uint8_t *heap,size_t bytes,
                              uint32_t handle,uint32_t scalar,uint32_t request,uint32_t *out) {
    return files.dispatch(*id,up!=0,heap,bytes,handle,scalar,request,*out);
}
extern "C" int32_t old_dispatch(uint8_t *heap,uint32_t scalar,uint32_t request,uint32_t *out) {
    QcomFastrpcListener other{};
    qcom_flis_init(&other,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr);
    return qcom_flis_dispatch(&other,heap,FLIS_H_APPS_STD,scalar,request,out);
}
