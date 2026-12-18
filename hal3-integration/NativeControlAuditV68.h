#pragma once
#include <system/camera_metadata.h>
#include <cstdlib>
#include <cstring>
#include <cstdio>

// Observe native packets before presentation/filtering. No request is changed,
// no lock is activated and presence alone is not proof that a control works.
inline void quark_native_control_audit_v68(const camera_metadata_t* metadata,
        bool result,unsigned packet) {
    const char* enabled=std::getenv("QUARK_HAL3_NATIVE_LOCK_AUDIT_TEST");
    if(!enabled || std::strcmp(enabled,"1"))return;
    const char* kind=result?"result":"default";
    if(!metadata || validate_camera_metadata_structure(metadata,nullptr)!=0 ||
            get_camera_metadata_entry_count(metadata)>4096) {
        std::printf("native_lock_audit_v68 kind=%s packet=%u metadata_valid=0\n",kind,packet);return;
    }
    const uint32_t tags[]={ANDROID_CONTROL_AE_LOCK,ANDROID_CONTROL_AWB_LOCK};
    for(uint32_t tag:tags) {
        camera_metadata_ro_entry_t entry{};
        const bool present=find_camera_metadata_ro_entry(metadata,tag,&entry)==0;
        const bool valid=present && entry.type==TYPE_BYTE && entry.count==1 && entry.data.u8[0]<=1;
        std::printf("native_lock_v68 kind=%s packet=%u tag=%#x present=%d type=%d count=%zu valid_bool=%d value=%d control=%s\n",
            kind,packet,tag,present,present?entry.type:-1,present?entry.count:0,valid,valid?entry.data.u8[0]:-1,
            tag==tags[0]?"ae_lock":"awb_lock");
    }
    if(packet==1) {
        for(size_t i=0;i<get_camera_metadata_entry_count(metadata);++i) {
            camera_metadata_ro_entry_t entry{};
            if(get_camera_metadata_ro_entry(metadata,i,&entry)!=0)return;
            std::printf("native_schema_v68 kind=%s tag=%#x type=%u count=%zu\n",kind,entry.tag,entry.type,entry.count);
        }
    }
}
