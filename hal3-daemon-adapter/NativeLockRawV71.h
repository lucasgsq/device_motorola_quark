#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

struct QuarkNativeLockRawV71 {
    uint32_t session=0;
    uint32_t frame=0;
    uint32_t version=0;
    uint32_t ae_raw=0;
    uint32_t awb_raw=0;
    uint32_t present_mask=0; // bit 0: AEC lock; bit 1: AWB lock
    bool have_frame=false;
};

inline uint32_t quark_lock_read_word_v71(const void* base,size_t offset) {
    uint32_t value=0;
    if(base)std::memcpy(&value,static_cast<const uint8_t*>(base)+offset,sizeof(value));
    return value;
}

// The Qualcomm camera interface declares both lock parameters as uint32_t[1].
// The event carries 32-bit pointers because the Quark userspace ABI is ARM32.
inline QuarkNativeLockRawV71 quark_read_native_lock_raw_v71(const void* event) {
    QuarkNativeLockRawV71 out{};
    if(!event)return out;
    const auto payload=reinterpret_cast<const void*>(static_cast<uintptr_t>(quark_lock_read_word_v71(event,20)));
    if(!payload)return out;
    const uint32_t count=quark_lock_read_word_v71(payload,4);
    const auto entries=reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(quark_lock_read_word_v71(payload,8)));
    if(!entries || count>256)return out;
    out.session=quark_lock_read_word_v71(event,4)>>16;
    for(uint32_t i=0;i<count;++i) {
        const auto entry=entries+i*8;
        const uint32_t parameter=quark_lock_read_word_v71(entry,0);
        const auto data=reinterpret_cast<const void*>(static_cast<uintptr_t>(quark_lock_read_word_v71(entry,4)));
        if(!data)continue;
        if(parameter==0)out.version=quark_lock_read_word_v71(data,0);
        else if(parameter==93) {
            out.frame=quark_lock_read_word_v71(data,0);
            out.have_frame=true;
        } else if(parameter==8) {
            out.ae_raw=quark_lock_read_word_v71(data,0);
            out.present_mask|=1u;
        } else if(parameter==10) {
            out.awb_raw=quark_lock_read_word_v71(data,0);
            out.present_mask|=2u;
        }
    }
    return out;
}
