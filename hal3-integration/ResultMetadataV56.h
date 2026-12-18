#pragma once
#include <system/camera_metadata.h>
#include <cstdlib>
#include <cstring>
#include <cstdint>

inline bool quark_result_policy_enabled_v56() {
    const char* value=std::getenv("QUARK_HAL3_RESULT_POLICY_TEST");
    return value && std::strcmp(value,"1")==0;
}
inline const int32_t* quark_result_keys_v56(size_t* count) {
    static const int32_t keys[]={ANDROID_SENSOR_TIMESTAMP,ANDROID_SENSOR_EXPOSURE_TIME,
        ANDROID_CONTROL_AF_MODE,ANDROID_CONTROL_AF_STATE,ANDROID_CONTROL_AE_STATE,
        ANDROID_CONTROL_AWB_MODE,ANDROID_CONTROL_AWB_STATE,ANDROID_REQUEST_ID};
    *count=sizeof(keys)/sizeof(keys[0]);return keys;
}
// Owned copy containing only the declared conservative result contract. Never
// manufacture measurements, echo requests as measurements, or modify native data.
inline camera_metadata_t* quark_result_metadata_v56(const camera_metadata_t* source,unsigned* dropped) {
    if(dropped)*dropped=0;
    if(!source || validate_camera_metadata_structure(source,nullptr)!=0 ||
            get_camera_metadata_entry_count(source)>4096)return nullptr;
    size_t count=0;const int32_t* keys=quark_result_keys_v56(&count);
    camera_metadata_t* output=allocate_camera_metadata(count,128);
    if(!output)return nullptr;
    bool timestamp=false;uint32_t seen=0;
    for(size_t n=0;n<get_camera_metadata_entry_count(source);++n) {
        camera_metadata_ro_entry_t entry{};
        if(get_camera_metadata_ro_entry(source,n,&entry)!=0){free_camera_metadata(output);return nullptr;}
        size_t slot=0;for(;slot<count;++slot)if(static_cast<uint32_t>(keys[slot])==entry.tag)break;
        if(slot==count){if(dropped)++*dropped;continue;}
        const bool sensor=entry.tag==ANDROID_SENSOR_TIMESTAMP || entry.tag==ANDROID_SENSOR_EXPOSURE_TIME;
        const bool request_id=entry.tag==ANDROID_REQUEST_ID;
        const int expected=sensor?TYPE_INT64:request_id?TYPE_INT32:TYPE_BYTE;
        bool valid=entry.type==expected && entry.count==1 && !(seen&(1u<<slot));
        if(valid && sensor)valid=entry.data.i64[0]>0;
        if(valid && expected==TYPE_BYTE) {
            const unsigned maximum=entry.tag==ANDROID_CONTROL_AF_STATE?6:
                entry.tag==ANDROID_CONTROL_AWB_STATE?3:entry.tag==ANDROID_CONTROL_AE_STATE?5:
                entry.tag==ANDROID_CONTROL_AWB_MODE?8:5;
            valid=entry.data.u8[0]<=maximum;
        }
        if(!valid || add_camera_metadata_entry(output,entry.tag,entry.data.u8,entry.count)!=0) {
            free_camera_metadata(output);return nullptr;
        }
        seen|=1u<<slot;timestamp|=entry.tag==ANDROID_SENSOR_TIMESTAMP;
    }
    if(!timestamp || validate_camera_metadata_structure(output,nullptr)!=0) {
        free_camera_metadata(output);return nullptr;
    }
    return output;
}
