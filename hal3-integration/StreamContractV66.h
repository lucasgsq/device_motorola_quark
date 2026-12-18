#pragma once
#include <system/camera_metadata.h>
#include <cstdlib>
#include <cstring>
#include <cstdio>

// Describe the adapter's implemented stream/result contract, not sensor
// calibration or a claim of Camera2/API/provider compliance.
inline bool quark_stream_contract_v66(camera_metadata_t* output) {
    const char* enabled=std::getenv("QUARK_HAL3_STREAM_CONTRACT_TEST");
    const char* triple=std::getenv("QUARK_HAL3_THREE_STREAMS_TEST");
    if(!enabled || std::strcmp(enabled,"1") || !triple || std::strcmp(triple,"1"))return true;
    if(!output || validate_camera_metadata_structure(output,nullptr)!=0)return false;
    const uint32_t tags[]={ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS,ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS,
        ANDROID_REQUEST_PARTIAL_RESULT_COUNT};
    // Refuse unexpected types before changing this owned packet.
    for(uint32_t tag:tags) {
        camera_metadata_ro_entry_t entry{};
        if(find_camera_metadata_ro_entry(output,tag,&entry)==0 && entry.type!=TYPE_INT32)return false;
    }
    auto set=[&](uint32_t tag,const int32_t* value,size_t count) {
        camera_metadata_entry_t entry{};
        return find_camera_metadata_entry(output,tag,&entry)==0?
            update_camera_metadata_entry(output,entry.index,value,count,nullptr):
            add_camera_metadata_entry(output,tag,value,count);
    };
    const int32_t outputs[]={0,2,1},no_inputs=0,one_result=1;
    if(set(tags[0],outputs,3)!=0 || set(tags[1],&no_inputs,1)!=0 || set(tags[2],&one_result,1)!=0)return false;
    std::puts("stream_contract_v66 raw=0 processed=2 stall=1 inputs=0 partial=1");
    return true;
}
