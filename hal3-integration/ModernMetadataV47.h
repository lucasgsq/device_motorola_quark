#pragma once
#include <hardware/gralloc.h>
#include "TemplateDefaultsV54.h"
#include "ResultMetadataV56.h"
#include <system/camera_metadata.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <vector>

// Presentation bridge for the isolated test module. This does not certify
// BACKWARD_COMPATIBLE, manual sensor, RAW or HAL device API 3.2.
inline bool quark_modern_metadata_v47(int id,const camera_metadata_t* source,camera_metadata_t* output) {
    auto set=[&](uint32_t tag,const void* data,size_t count) {
        camera_metadata_entry_t entry{};
        return find_camera_metadata_entry(output,tag,&entry)==0?
            update_camera_metadata_entry(output,entry.index,data,count,nullptr):
            add_camera_metadata_entry(output,tag,data,count);
    };
    camera_metadata_ro_entry_t processed{},periods{},jpeg{},pixels{},physical{};
    if(find_camera_metadata_ro_entry(source,ANDROID_SCALER_AVAILABLE_PROCESSED_SIZES,&processed)!=0 ||
        processed.type!=TYPE_INT32 || !processed.count || processed.count%2 || processed.count>128 ||
        find_camera_metadata_ro_entry(source,ANDROID_SCALER_AVAILABLE_PROCESSED_MIN_DURATIONS,&periods)!=0 ||
        periods.type!=TYPE_INT64 || periods.count!=processed.count/2 ||
        find_camera_metadata_ro_entry(source,ANDROID_SCALER_AVAILABLE_JPEG_SIZES,&jpeg)!=0 ||
        jpeg.type!=TYPE_INT32 || !jpeg.count || jpeg.count%2 || jpeg.count>128)return false;
    std::vector<int32_t> streams;
    std::vector<int64_t> durations;
    auto add=[&](int format,int width,int height,int64_t duration) {
        if(width<=0 || height<=0 || width>5248 || height>3936 || width%2 || height%2 ||
            duration<=0 || duration>10000000000LL)return false;
        for(size_t n=0;n<streams.size();n+=4)
            if(streams[n]==format && streams[n+1]==width && streams[n+2]==height)return false;
        streams.insert(streams.end(),{format,width,height,0});
        durations.insert(durations.end(),{format,width,height,duration});return true;
    };
    for(size_t n=0;n<processed.count;n+=2) {
        const int w=processed.data.i32[n],h=processed.data.i32[n+1];
        const int64_t native_period=periods.data.i64[n/2];
        // Source sizes/durations are copied from native HAL metadata. The only
        // video exception is the rear 4K/24 mode already exercised on hardware.
        const int64_t period=id==0 && w==3840 && h==2160?41666667LL:native_period;
        if(!add(HAL_PIXEL_FORMAT_YCbCr_420_888,w,h,period) ||
            !add(HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,w,h,period))return false;
    }
    for(size_t n=0;n<jpeg.count;n+=2) {
        const int w=jpeg.data.i32[n],h=jpeg.data.i32[n+1];int64_t period=0;
        for(size_t p=0;p<processed.count;p+=2)
            if(processed.data.i32[p]==w && processed.data.i32[p+1]==h)period=periods.data.i64[p/2];
        // Do not guess JPEG timing for sizes absent from the native processed list.
        if(!add(HAL_PIXEL_FORMAT_BLOB,w,h,period))return false;
    }
    if(set(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,streams.data(),streams.size())!=0 ||
        set(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,durations.data(),durations.size())!=0)return false;
    // Conservative lists of controls exercised by the probe and result fields
    // actually observed. No ISO, frame-duration or manual-exposure request support.
    const int32_t requests[]={ANDROID_CONTROL_MODE,ANDROID_CONTROL_CAPTURE_INTENT,
        ANDROID_CONTROL_AE_MODE,ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
        ANDROID_CONTROL_AF_MODE,ANDROID_CONTROL_AF_TRIGGER,ANDROID_CONTROL_AF_TRIGGER_ID,
        ANDROID_CONTROL_AWB_MODE};
    size_t result_count=0;
    const int32_t* results=quark_result_keys_v56(&result_count);
    if(set(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,requests,sizeof(requests)/sizeof(requests[0]))!=0 ||
        set(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS,results,result_count)!=0)return false;
    if(quark_template_defaults_enabled_v54()) {
        // The exported request-key list above omits all metering-region controls.
        // Expose zero supported regions with the required AE/AWB/AF tuple shape;
        // do not guess the meaning of the malformed legacy one-element value.
        const int32_t regions[3]={0,0,0};
        if(set(ANDROID_CONTROL_MAX_REGIONS,regions,3)!=0)return false;
        std::printf("region_keys_v54 camera=%d ae=0 awb=0 af=0 request_regions_exposed=0\n",id);
    }
    // AR0261: manufacturer specifies 1.4 um square pixels. The exposed Quark
    // pixel array is 1920x1080. Calculated imaging area, not lens calibration:
    // https://www.onsemi.com/products/sensors/image-sensors/ar0261
    if(id==1 && find_camera_metadata_ro_entry(source,ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE,&pixels)==0 &&
        pixels.type==TYPE_INT32 && pixels.count==2 && pixels.data.i32[0]==1920 && pixels.data.i32[1]==1080 &&
        find_camera_metadata_ro_entry(source,ANDROID_SENSOR_INFO_PHYSICAL_SIZE,&physical)==0 &&
        physical.type==TYPE_FLOAT && physical.count==2 && physical.data.f[0]==0 && physical.data.f[1]==0) {
        const float area_mm[2]={1920.0f*1.4f/1000.0f,1080.0f*1.4f/1000.0f};
        if(set(ANDROID_SENSOR_INFO_PHYSICAL_SIZE,area_mm,2)!=0)return false;
        std::printf("modern_metadata_v47 camera=1 physical_area_calculated_mm=%.6f,%.6f pixel_pitch_um=1.4\n",area_mm[0],area_mm[1]);
    }
    // A zero exposure range is invalid. It is optional without MANUAL_SENSOR;
    // remove the invalid value rather than manufacture a range.
    camera_metadata_ro_entry_t exposure{},capabilities{};bool manual=false;
    if(find_camera_metadata_ro_entry(source,ANDROID_REQUEST_AVAILABLE_CAPABILITIES,&capabilities)==0 && capabilities.type==TYPE_BYTE)
        for(size_t n=0;n<capabilities.count;++n)manual|=capabilities.data.u8[n]==ANDROID_REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR;
    if(!manual && find_camera_metadata_ro_entry(output,ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE,&exposure)==0 &&
        exposure.type==TYPE_INT64 && exposure.count==2 && (exposure.data.i64[0]<=0 || exposure.data.i64[1]<exposure.data.i64[0])) {
        if(delete_camera_metadata_entry(output,exposure.index)!=0)return false;
    }
    std::printf("modern_metadata_v47 camera=%d streams=%zu request_keys=%zu result_keys=%zu capabilities_not_upgraded=1\n",
        id,streams.size()/4,sizeof(requests)/sizeof(requests[0]),result_count);
    return true;
}
