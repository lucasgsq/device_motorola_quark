#pragma once
#include <system/camera_metadata.h>
#include <hardware/gralloc.h>
#include <cstdint>

// Check a single output against actual native declarations, before teardown.
// This does not certify a combination or assume every pair of sizes can coexist.
inline bool quark_advertised_stream_v67(const camera_metadata_t* metadata,
        int format,uint32_t width,uint32_t height) {
    if(!metadata || !width || !height || width>0x7fffffff || height>0x7fffffff)return false;
    if(format!=HAL_PIXEL_FORMAT_BLOB && format!=HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED &&
            format!=HAL_PIXEL_FORMAT_YCbCr_420_888)return false;
    camera_metadata_ro_entry_t entry{};
    if(find_camera_metadata_ro_entry(metadata,ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,&entry)==0) {
        if(entry.type!=TYPE_INT32 || !entry.count || entry.count>16384 || entry.count%4)return false;
        for(size_t i=0;i<entry.count;i+=4)
            if(entry.data.i32[i]==format && entry.data.i32[i+1]==static_cast<int32_t>(width) &&
                    entry.data.i32[i+2]==static_cast<int32_t>(height) && entry.data.i32[i+3]==0)return true;
        return false;
    }
    const uint32_t tag=format==HAL_PIXEL_FORMAT_BLOB?ANDROID_SCALER_AVAILABLE_JPEG_SIZES:
        ANDROID_SCALER_AVAILABLE_PROCESSED_SIZES;
    if(find_camera_metadata_ro_entry(metadata,tag,&entry)!=0 || entry.type!=TYPE_INT32 ||
            !entry.count || entry.count>4096 || entry.count%2)return false;
    for(size_t i=0;i<entry.count;i+=2)
        if(entry.data.i32[i]==static_cast<int32_t>(width) && entry.data.i32[i+1]==static_cast<int32_t>(height))return true;
    return false;
}
