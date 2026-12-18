#pragma once
#include "ResultMetadataV56.h"
#include <cstdio>

// Conservative statements about this adapter, not inferred sensor calibration.
inline bool quark_contract_static_v56(int id,camera_metadata_t* output) {
    if(!quark_result_policy_enabled_v56())return true;
    camera_metadata_ro_entry_t requests{};
    if(!output || find_camera_metadata_ro_entry(output,ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,&requests)!=0 ||
            requests.type!=TYPE_INT32 || !requests.count || requests.count>4096)return false;
    auto contains=[&](int32_t tag) {
        for(size_t n=0;n<requests.count;++n)if(requests.data.i32[n]==tag)return true;
        return false;
    };
    // Snapshot before updates, which may move metadata entries/data.
    const bool ae_lock=contains(ANDROID_CONTROL_AE_LOCK),awb_lock=contains(ANDROID_CONTROL_AWB_LOCK);
    auto set=[&](uint32_t tag,const void* data,size_t count) {
        camera_metadata_entry_t entry{};
        return find_camera_metadata_entry(output,tag,&entry)==0?
            update_camera_metadata_entry(output,entry.index,data,count,nullptr):
            add_camera_metadata_entry(output,tag,data,count);
    };
    const uint8_t no=0;
    if(!ae_lock && set(ANDROID_CONTROL_AE_LOCK_AVAILABLE,&no,1)!=0)return false;
    if(!awb_lock && set(ANDROID_CONTROL_AWB_LOCK_AVAILABLE,&no,1)!=0)return false;
    camera_metadata_ro_entry_t entry{};
    if(find_camera_metadata_ro_entry(output,ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE,&entry)!=0) {
        const uint8_t unknown=ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN;
        if(set(ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE,&unknown,1)!=0)return false;
    } else if(entry.type!=TYPE_BYTE || entry.count!=1 || entry.data.u8[0]>1)return false;
    if(find_camera_metadata_ro_entry(output,ANDROID_SYNC_MAX_LATENCY,&entry)!=0) {
        const int32_t unknown=ANDROID_SYNC_MAX_LATENCY_UNKNOWN;
        if(set(ANDROID_SYNC_MAX_LATENCY,&unknown,1)!=0)return false;
    } else if(entry.type!=TYPE_INT32 || entry.count!=1 || entry.data.i32[0]<-1)return false;
    std::printf("contract_static_v56 camera=%d ae_lock_exposed=%d awb_lock_exposed=%d unknowns_not_measured=1\n",id,ae_lock,awb_lock);
    return true;
}
