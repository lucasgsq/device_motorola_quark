#pragma once
#include <system/camera_metadata.h>
#include <cstdlib>
#include <cstring>
#include <cstdio>

// Isolated opt-in only. No replacement calibration or capabilities are invented.
inline bool quark_optional_static_v55(int id, camera_metadata_t* output) {
    const char* enabled=std::getenv("QUARK_HAL3_OPTIONAL_STATIC_TEST");
    if(!enabled || std::strcmp(enabled,"1")!=0)return true;
    if(!output || validate_camera_metadata_structure(output,nullptr)!=0)return false;
    camera_metadata_ro_entry_t capabilities{};
    bool raw=false;
    const int found=find_camera_metadata_ro_entry(output,ANDROID_REQUEST_AVAILABLE_CAPABILITIES,&capabilities);
    if(found==0) {
        // A malformed declaration cannot establish that RAW is absent.
        if(capabilities.type!=TYPE_BYTE || capabilities.count==0)return false;
        for(size_t n=0;n<capabilities.count;++n)
            raw|=capabilities.data.u8[n]==ANDROID_REQUEST_AVAILABLE_CAPABILITIES_RAW;
    }
    unsigned removed_gain=0,removed_white=0;
    camera_metadata_ro_entry_t entry{};
    if(find_camera_metadata_ro_entry(output,ANDROID_SENSOR_BASE_GAIN_FACTOR,&entry)==0 &&
            (entry.type!=TYPE_RATIONAL || entry.count!=1 ||
             entry.data.r[0].numerator<=0 || entry.data.r[0].denominator<=0)) {
        // Deprecated optional FUTURE field in the Android 11 schema.
        if(delete_camera_metadata_entry(output,entry.index)!=0)return false;
        removed_gain=1;
    }
    if(find_camera_metadata_ro_entry(output,ANDROID_SENSOR_INFO_WHITE_LEVEL,&entry)==0 &&
            (entry.type!=TYPE_INT32 || entry.count!=1 || entry.data.i32[0]<=0)) {
        // whiteLevel is required for RAW. Do not hide a broken RAW contract.
        if(raw) {
            std::printf("optional_static_v55 camera=%d raw_contract_invalid=1\n",id);
            return false;
        }
        if(delete_camera_metadata_entry(output,entry.index)!=0)return false;
        removed_white=1;
    }
    std::printf("optional_static_v55 camera=%d removed_gain=%u removed_white=%u raw=%d calibration_invented=0\n",
        id,removed_gain,removed_white,raw);
    return validate_camera_metadata_structure(output,nullptr)==0;
}
