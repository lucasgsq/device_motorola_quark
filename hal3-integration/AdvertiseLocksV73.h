#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <system/camera_metadata.h>

// Test-module-only opt-in. This does not add support to the production HAL.
inline bool quark_advertise_lock_capabilities_v73(int camera_id,camera_metadata_t* metadata) {
    const char* enabled=std::getenv("QUARK_HAL3_LOCK_CAPABILITY_V73_TEST");
    if(!enabled || std::strcmp(enabled,"1")!=0)return true;
    if(camera_id!=0 || !metadata)return true;

    camera_metadata_ro_entry_t requests{};
    if(find_camera_metadata_ro_entry(metadata,ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,&requests)!=0 ||
            requests.type!=TYPE_INT32 || !requests.count || requests.count>4094)return false;
    std::vector<int32_t> keys(requests.data.i32,requests.data.i32+requests.count);
    auto add_key=[&](int32_t key) {
        if(std::find(keys.begin(),keys.end(),key)==keys.end())keys.push_back(key);
    };
    add_key(ANDROID_CONTROL_AE_LOCK);
    add_key(ANDROID_CONTROL_AWB_LOCK);

    auto set=[&](uint32_t tag,const void* data,size_t count) {
        camera_metadata_entry_t entry{};
        return find_camera_metadata_entry(metadata,tag,&entry)==0?
            update_camera_metadata_entry(metadata,entry.index,data,count,nullptr):
            add_camera_metadata_entry(metadata,tag,data,count);
    };
    const uint8_t yes=1;
    if(set(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,keys.data(),keys.size())!=0 ||
            set(ANDROID_CONTROL_AE_LOCK_AVAILABLE,&yes,1)!=0 ||
            set(ANDROID_CONTROL_AWB_LOCK_AVAILABLE,&yes,1)!=0)return false;

    camera_metadata_ro_entry_t verified_keys{},ae{},awb{};
    if(find_camera_metadata_ro_entry(metadata,ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,&verified_keys)!=0 ||
            verified_keys.type!=TYPE_INT32 || find_camera_metadata_ro_entry(metadata,ANDROID_CONTROL_AE_LOCK_AVAILABLE,&ae)!=0 ||
            find_camera_metadata_ro_entry(metadata,ANDROID_CONTROL_AWB_LOCK_AVAILABLE,&awb)!=0)return false;
    auto contains=[&](uint32_t tag) {
        for(size_t i=0;i<verified_keys.count;++i)if(static_cast<uint32_t>(verified_keys.data.i32[i])==tag)return true;
        return false;
    };
    const bool valid=contains(ANDROID_CONTROL_AE_LOCK) && contains(ANDROID_CONTROL_AWB_LOCK) &&
        ae.type==TYPE_BYTE && ae.count==1 && ae.data.u8[0]==1 &&
        awb.type==TYPE_BYTE && awb.count==1 && awb.data.u8[0]==1;
    std::printf("lock_capabilities_v73 camera=%d request_ae=%d request_awb=%d ae_available=%d awb_available=%d valid=%d test_only=1\n",
        camera_id,contains(ANDROID_CONTROL_AE_LOCK),contains(ANDROID_CONTROL_AWB_LOCK),
        ae.type==TYPE_BYTE && ae.count==1?ae.data.u8[0]:-1,
        awb.type==TYPE_BYTE && awb.count==1?awb.data.u8[0]:-1,valid);
    return valid;
}
