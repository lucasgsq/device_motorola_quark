#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

struct QuarkNativeLockFieldsV72 {
    uint32_t session=0;
    uint32_t frame=0;
    uint32_t version=0;
    uint32_t ae_raw=0;
    uint32_t awb_raw=0;
    uint32_t present_mask=0;
    bool have_frame=false;
};

inline uint32_t quark_lock_fields_word_v72(const void* base,size_t offset) {
    uint32_t value=0;
    if(base)std::memcpy(&value,static_cast<const uint8_t*>(base)+offset,sizeof(value));
    return value;
}

// The v71 trace showed event entries 7 and 9 tracking AE/AWB lock requests.
// This probe records those event indices without changing the event or call.
inline QuarkNativeLockFieldsV72 quark_read_native_lock_fields_v72(const void* event) {
    QuarkNativeLockFieldsV72 out{};
    if(!event)return out;
    const auto payload=reinterpret_cast<const void*>(static_cast<uintptr_t>(quark_lock_fields_word_v72(event,20)));
    if(!payload)return out;
    const uint32_t count=quark_lock_fields_word_v72(payload,4);
    const auto entries=reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(quark_lock_fields_word_v72(payload,8)));
    if(!entries || count>256)return out;
    out.session=quark_lock_fields_word_v72(event,4)>>16;
    for(uint32_t i=0;i<count;++i) {
        const auto entry=entries+i*8;
        const uint32_t parameter=quark_lock_fields_word_v72(entry,0);
        const auto data=reinterpret_cast<const void*>(static_cast<uintptr_t>(quark_lock_fields_word_v72(entry,4)));
        if(!data)continue;
        if(parameter==0)out.version=quark_lock_fields_word_v72(data,0);
        else if(parameter==93) {
            out.frame=quark_lock_fields_word_v72(data,0);
            out.have_frame=true;
        } else if(parameter==7) {
            out.ae_raw=quark_lock_fields_word_v72(data,0);
            out.present_mask|=1u;
        } else if(parameter==9) {
            out.awb_raw=quark_lock_fields_word_v72(data,0);
            out.present_mask|=2u;
        }
    }
    return out;
}
