#pragma once

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <system/camera_metadata.h>

struct QuarkRequestSettingsV70 {
    int valid = 0;
    int ae_present = 0;
    int ae_type = -1;
    int ae_count = 0;
    int ae_value = -1;
    int awb_present = 0;
    int awb_type = -1;
    int awb_count = 0;
    int awb_value = -1;
};

inline QuarkRequestSettingsV70 quark_read_request_settings_v70(
        const camera_metadata_t* metadata) {
    QuarkRequestSettingsV70 out{};
    if (!metadata || validate_camera_metadata_structure(metadata, nullptr) != 0 ||
            get_camera_metadata_size(metadata) > 1024 * 1024) return out;
    out.valid = 1;
    camera_metadata_ro_entry_t entry{};
    if (find_camera_metadata_ro_entry(metadata, ANDROID_CONTROL_AE_LOCK, &entry) == 0) {
        out.ae_present = 1;
        out.ae_type = entry.type;
        out.ae_count = static_cast<int>(entry.count);
        out.ae_value = entry.type == TYPE_BYTE && entry.count == 1 ? entry.data.u8[0] : -2;
    }
    if (find_camera_metadata_ro_entry(metadata, ANDROID_CONTROL_AWB_LOCK, &entry) == 0) {
        out.awb_present = 1;
        out.awb_type = entry.type;
        out.awb_count = static_cast<int>(entry.count);
        out.awb_value = entry.type == TYPE_BYTE && entry.count == 1 ? entry.data.u8[0] : -2;
    }
    return out;
}

inline void quark_audit_request_forward_v70(uint32_t frame,
        const char* request_source, const camera_metadata_t* request_settings,
        const char* backend_source, const camera_metadata_t* backend_settings) {
    const char* enabled = std::getenv("QUARK_HAL3_REQUEST_FORWARD_AUDIT_TEST");
    if (!enabled || enabled[0] != '1' || enabled[1] != '\0') return;
    static std::atomic<unsigned> rows{0};
    if (rows.fetch_add(1, std::memory_order_relaxed) >= 256) return;
    const auto request = quark_read_request_settings_v70(request_settings);
    const auto backend = quark_read_request_settings_v70(backend_settings);
    std::printf("request_forward_v70 frame=%u request_source=%s request_valid=%d request_ae_present=%d request_ae_type=%d request_ae_count=%d request_ae=%d request_awb_present=%d request_awb_type=%d request_awb_count=%d request_awb=%d backend_source=%s backend_valid=%d backend_ae_present=%d backend_ae_type=%d backend_ae_count=%d backend_ae=%d backend_awb_present=%d backend_awb_type=%d backend_awb_count=%d backend_awb=%d same_settings=%d\n",
            frame, request_source ? request_source : "unknown", request.valid,
            request.ae_present, request.ae_type, request.ae_count, request.ae_value,
            request.awb_present, request.awb_type, request.awb_count, request.awb_value,
            backend_source ? backend_source : "unknown", backend.valid,
            backend.ae_present, backend.ae_type, backend.ae_count, backend.ae_value,
            backend.awb_present, backend.awb_type, backend.awb_count, backend.awb_value,
            request_settings && request_settings == backend_settings ? 1 : 0);
}
