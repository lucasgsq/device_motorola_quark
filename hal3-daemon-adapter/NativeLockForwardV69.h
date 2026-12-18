#pragma once
#include <cstdint>
#include <cstring>

// Read only the two one-byte native command values. Parameter IDs8/10 match
// the reviewed cam_types enum and existing observed super-parameter batches.
struct QuarkNativeLockForwardV69 {
    int ae=-1,awb=-1;
    void observe(uint32_t parameter,const void* data) {
        if(!data || (parameter!=8 && parameter!=10))return;
        uint8_t value=0;std::memcpy(&value,data,1);
        const int observed=value<=1?value:-2;
        if(parameter==8)ae=observed;else awb=observed;
    }
};
