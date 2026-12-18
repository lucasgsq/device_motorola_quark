#pragma once
#include <hardware/camera3.h>
#include <system/camera_metadata.h>
#include <cstdlib>
#include <cstring>
#include <cstdio>

inline bool quark_template_defaults_enabled_v54() {
    const char* value=std::getenv("QUARK_HAL3_TEMPLATE_DEFAULTS_TEST");
    return value && std::strcmp(value,"1")==0;
}
// Only advertised FPS/AF choices are inserted. Preserve valid FPS and photo AF;
// video AF is canonical to avoid the legacy constructor's call-order leakage.
// This repairs defaults, not manual control support or sensor measurements.
inline camera_metadata_t* quark_template_defaults_v54(const camera_metadata_t* source,
        const camera_metadata_t* characteristics,int type) {
    if(!source || type<1 || type>6 || validate_camera_metadata_structure(source,nullptr)!=0)return nullptr;
    if(type==6)return clone_camera_metadata(source); // Do not invent MANUAL_SENSOR.
    if(!characteristics)return nullptr;
    camera_metadata_ro_entry_t ranges{},modes{},fps{},focus{};
    if(find_camera_metadata_ro_entry(characteristics,ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES,&ranges)!=0 ||
        ranges.type!=TYPE_INT32 || ranges.count<2 || ranges.count>128 || ranges.count%2 ||
        find_camera_metadata_ro_entry(characteristics,ANDROID_CONTROL_AF_AVAILABLE_MODES,&modes)!=0 ||
        modes.type!=TYPE_BYTE || !modes.count || modes.count>32)return nullptr;
    auto supported_pair=[&](int low,int high) {
        if(low<1 || high<low || high>120)return false;
        for(size_t n=0;n<ranges.count;n+=2)if(ranges.data.i32[n]==low && ranges.data.i32[n+1]==high)return true;
        return false;
    };
    auto supported_focus=[&](uint8_t mode){for(size_t n=0;n<modes.count;++n)if(modes.data.u8[n]==mode)return true;return false;};
    const bool video=type==CAMERA3_TEMPLATE_VIDEO_RECORD || type==CAMERA3_TEMPLATE_VIDEO_SNAPSHOT;
    int32_t pair[2]={0,0};
    const bool have_fps=find_camera_metadata_ro_entry(source,ANDROID_CONTROL_AE_TARGET_FPS_RANGE,&fps)==0;
    if(have_fps && fps.type!=TYPE_INT32)return nullptr;
    if(have_fps && fps.count==2 && supported_pair(fps.data.i32[0],fps.data.i32[1])) {
        pair[0]=fps.data.i32[0];pair[1]=fps.data.i32[1];
    } else {
        const int preferred_low=video?30:15;
        if(supported_pair(preferred_low,30)){pair[0]=preferred_low;pair[1]=30;}
        else if(supported_pair(30,30)){pair[0]=30;pair[1]=30;}
        else for(size_t n=0;n<ranges.count;n+=2)if(supported_pair(ranges.data.i32[n],ranges.data.i32[n+1])) {
            pair[0]=ranges.data.i32[n];pair[1]=ranges.data.i32[n+1];break;
        }
    }
    if(!pair[0])return nullptr;
    uint8_t mode=ANDROID_CONTROL_AF_MODE_OFF;bool found=false;
    const bool have_mode=find_camera_metadata_ro_entry(source,ANDROID_CONTROL_AF_MODE,&focus)==0;
    if(have_mode && focus.type!=TYPE_BYTE)return nullptr;
    if(!video && have_mode && focus.count==1 && supported_focus(focus.data.u8[0])){mode=focus.data.u8[0];found=true;}
    if(!found){
        const uint8_t choices[]={static_cast<uint8_t>(video?ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO:ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE),
            ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE,ANDROID_CONTROL_AF_MODE_AUTO,ANDROID_CONTROL_AF_MODE_OFF};
        for(uint8_t choice:choices)if(supported_focus(choice)){mode=choice;found=true;break;}
    }
    if(!found)return nullptr;
    const size_t entries=get_camera_metadata_entry_count(source),bytes=get_camera_metadata_data_count(source);
    if(entries>4096 || bytes>1024*1024)return nullptr;
    camera_metadata_t* result=allocate_camera_metadata(entries+4,bytes+64);
    if(!result)return nullptr;
    int status=append_camera_metadata(result,source);
    auto set=[&](uint32_t tag,const void* value,size_t count,uint8_t expected) {
        camera_metadata_entry_t entry{};
        if(find_camera_metadata_entry(result,tag,&entry)==0) {
            if(entry.type!=expected)return -1;
            return update_camera_metadata_entry(result,entry.index,value,count,nullptr);
        }
        return add_camera_metadata_entry(result,tag,value,count);
    };
    const uint8_t idle=ANDROID_CONTROL_AF_TRIGGER_IDLE;const int32_t trigger_id=0;
    if(status==0)status=set(ANDROID_CONTROL_AE_TARGET_FPS_RANGE,pair,2,TYPE_INT32);
    if(status==0)status=set(ANDROID_CONTROL_AF_MODE,&mode,1,TYPE_BYTE);
    if(status==0)status=set(ANDROID_CONTROL_AF_TRIGGER,&idle,1,TYPE_BYTE);
    if(status==0)status=set(ANDROID_CONTROL_AF_TRIGGER_ID,&trigger_id,1,TYPE_INT32);
    if(status!=0){free_camera_metadata(result);return nullptr;}
    std::printf("template_defaults_v54 type=%d fps=%d,%d af=%u trigger=0 id=0\n",type,pair[0],pair[1],mode);
    return result;
}
