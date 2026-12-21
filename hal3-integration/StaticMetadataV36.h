#pragma once
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <system/camera_metadata.h>
#include <log/log.h>
#include "ModernMetadataV47.h"
#include "OptionalStaticV55.h"
#include "ContractStaticV56.h"
#include "StreamContractV66.h"
#include "AdvertiseLocksV73.h"
#include "PreviewOnlyV113.h"

// Opt-in, conservative presentation fixes. Sensor calibration is not invented.
inline camera_metadata_t* quark_static_metadata_v36(int id, const camera_metadata_t* source) {
    if (!source || validate_camera_metadata_structure(source, nullptr) != 0) return nullptr;
    camera_metadata_t* result = allocate_camera_metadata(get_camera_metadata_entry_count(source) + 16,
            get_camera_metadata_data_count(source) + 16384);
    if (!result) return nullptr;
    if (append_camera_metadata(result, source) != 0) { free_camera_metadata(result); return nullptr; }
    auto set = [&](uint32_t tag, const void* data, size_t count) {
        camera_metadata_entry_t entry{};
        return find_camera_metadata_entry(result, tag, &entry) == 0 ?
                update_camera_metadata_entry(result, entry.index, data, count, nullptr) :
                add_camera_metadata_entry(result, tag, data, count);
    };
    bool ok = true;
    camera_metadata_ro_entry_t capabilities{};
    if (find_camera_metadata_ro_entry(source, ANDROID_REQUEST_AVAILABLE_CAPABILITIES,
            &capabilities) != 0) {
        // CameraMetadataNative dereferences this mandatory HAL3 key while constructing
        // StreamConfigurationMap. The Quark pipeline has been exercised through capture.
        const uint8_t backward_compatible =
                ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE;
        ok &= set(ANDROID_REQUEST_AVAILABLE_CAPABILITIES, &backward_compatible, 1) == 0;
        ALOGI("QuarkHAL3StaticV36: camera=%d missing request capabilities; added BACKWARD_COMPATIBLE", id);
    } else if (capabilities.type != TYPE_BYTE || capabilities.count == 0) {
        ok = false;
        ALOGE("QuarkHAL3StaticV36: camera=%d has malformed request capabilities", id);
    }
    camera_metadata_ro_entry_t stall_durations{};
    if (find_camera_metadata_ro_entry(source, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,
            &stall_durations) != 0) {
        const int64_t no_stall_duration = 0;
        ok &= set(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, &no_stall_duration, 0) == 0;
        ALOGI("QuarkHAL3StaticV36: camera=%d missing stall durations; published empty array", id);
    }
    camera_metadata_ro_entry_t active{}, pixels{};
    if (find_camera_metadata_ro_entry(source, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &active) == 0 &&
            active.type == TYPE_INT32 && active.count == 2 &&
            find_camera_metadata_ro_entry(source, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, &pixels) == 0 &&
            pixels.type == TYPE_INT32 && pixels.count == 2 &&
            active.data.i32[0] == pixels.data.i32[0] && active.data.i32[1] == pixels.data.i32[1] &&
            pixels.data.i32[0] > 0 && pixels.data.i32[1] > 0) {
        const int32_t rectangle[4] = {0, 0, active.data.i32[0], active.data.i32[1]};
        ok &= set(ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, rectangle, 4) == 0;
        ALOGI("QuarkHAL3StaticV36: camera=%d active array dimensions converted to rectangle", id);
    }
    camera_metadata_ro_entry_t level{};
    if (find_camera_metadata_ro_entry(source, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &level) == 0 &&
            level.type == TYPE_BYTE && level.count == 1 &&
            level.data.u8[0] == ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_FULL) {
        const uint8_t limited = ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED;
        ok &= set(ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &limited, 1) == 0;
        ALOGI("QuarkHAL3StaticV36: camera=%d FULL declaration reduced pending compliance validation", id);
    }
    // The installed maximum is invalid (> five million). Until face detection
    // itself is validated, publish OFF only, rather than inventing a maximum.
    camera_metadata_ro_entry_t faces{};
    if (find_camera_metadata_ro_entry(source, ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, &faces) == 0 &&
            faces.type == TYPE_INT32 && faces.count == 1 &&
            (faces.data.i32[0] < 0 || faces.data.i32[0] > 100)) {
        const int32_t none = 0;
        const uint8_t off = ANDROID_STATISTICS_FACE_DETECT_MODE_OFF;
        ok &= set(ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, &none, 1) == 0;
        ok &= set(ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, &off, 1) == 0;
        ALOGI("QuarkHAL3StaticV36: camera=%d invalid face limit suppressed; face detection OFF", id);
    }
    if(ok) ok=quark_modern_metadata_v47(id,source,result);
    // The Quark rear IMX220 uses the LM3646 flash. The legacy metadata
    // omits it, so Android cannot discover the flash or system torch.
    if (ok && id == 0) {
        const uint8_t available = ANDROID_FLASH_INFO_AVAILABLE_TRUE;
        ok &= set(ANDROID_FLASH_INFO_AVAILABLE, &available, 1) == 0;
        camera_metadata_ro_entry_t modes{}, request_keys{};
        if (find_camera_metadata_ro_entry(result, ANDROID_CONTROL_AE_AVAILABLE_MODES,
                &modes) != 0 || modes.type != TYPE_BYTE || !modes.count ||
                find_camera_metadata_ro_entry(result, ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,
                &request_keys) != 0 || request_keys.type != TYPE_INT32 || !request_keys.count) {
            ok = false;
        } else {
            std::vector<uint8_t> ae_modes(modes.data.u8, modes.data.u8 + modes.count);
            std::vector<int32_t> requests(request_keys.data.i32,
                    request_keys.data.i32 + request_keys.count);
            for (const uint8_t mode : {static_cast<uint8_t>(ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH),
                    static_cast<uint8_t>(ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH)}) {
                if (std::find(ae_modes.begin(), ae_modes.end(), mode) == ae_modes.end())
                    ae_modes.push_back(mode);
            }
            for (const int32_t key : {ANDROID_FLASH_MODE, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER}) {
                if (std::find(requests.begin(), requests.end(), key) == requests.end())
                    requests.push_back(key);
            }
            ok &= set(ANDROID_CONTROL_AE_AVAILABLE_MODES, ae_modes.data(), ae_modes.size()) == 0;
            ok &= set(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, requests.data(), requests.size()) == 0;
        }
    }
    if(ok) ok=quark_optional_static_v55(id,result);
    if(ok) ok=quark_contract_static_v56(id,result);
    if(ok) ok=quark_stream_contract_v66(result);
    if(ok) ok=quark_advertise_lock_capabilities_v73(id,result);
    // Diagnostic only: hide JPEG/BLOB outputs to isolate the ISP scaler path.
    // Restore this after testing; still photo output is unavailable while enabled.
    const char* preview_limit_test = std::getenv("QUARK_HAL3_PREVIEW_ONLY_TEST");
    if (ok && preview_limit_test && std::strcmp(preview_limit_test, "1") == 0)
        ok = quark_preview_only_static_v113(id, result);
    // API1's Camera2 bridge rejects AF_OFF scene overrides on an auto-focus
    // lens unless infinity focus is calibrated. Preserve the lens calibration
    // and use a non-OFF AF mode already advertised by the HAL instead.
    camera_metadata_ro_entry_t scene_modes{}, scene_overrides{}, af_modes{};
    if (find_camera_metadata_ro_entry(result, ANDROID_CONTROL_AVAILABLE_SCENE_MODES,
            &scene_modes) == 0 && scene_modes.type == TYPE_BYTE && scene_modes.count > 0 &&
            scene_modes.count <= 64 &&
            find_camera_metadata_ro_entry(result, ANDROID_CONTROL_SCENE_MODE_OVERRIDES,
                    &scene_overrides) == 0 && scene_overrides.type == TYPE_BYTE &&
            scene_overrides.count == scene_modes.count * 3 &&
            find_camera_metadata_ro_entry(result, ANDROID_CONTROL_AF_AVAILABLE_MODES,
                    &af_modes) == 0 && af_modes.type == TYPE_BYTE && af_modes.count > 0) {
        const uint8_t preferred_af_modes[] = {
                ANDROID_CONTROL_AF_MODE_AUTO,
                ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE,
                ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO,
                ANDROID_CONTROL_AF_MODE_MACRO,
                ANDROID_CONTROL_AF_MODE_EDOF,
        };
        uint8_t replacement_af_mode = 0xff;
        for (const uint8_t candidate : preferred_af_modes) {
            if (std::find(af_modes.data.u8, af_modes.data.u8 + af_modes.count,
                    candidate) != af_modes.data.u8 + af_modes.count) {
                replacement_af_mode = candidate;
                break;
            }
        }
        if (replacement_af_mode != 0xff) {
            std::vector<uint8_t> normalized_overrides(scene_overrides.data.u8,
                    scene_overrides.data.u8 + scene_overrides.count);
            size_t replaced_af_off = 0;
            for (size_t i = 0; i < scene_modes.count; ++i) {
                const size_t af_index = i * 3 + 2;
                if (normalized_overrides[af_index] == ANDROID_CONTROL_AF_MODE_OFF) {
                    normalized_overrides[af_index] = replacement_af_mode;
                    ++replaced_af_off;
                }
            }
            if (replaced_af_off > 0) {
                ok &= set(ANDROID_CONTROL_SCENE_MODE_OVERRIDES,
                        normalized_overrides.data(), normalized_overrides.size()) == 0;
                ALOGI("QuarkHAL3StaticV121: camera=%d scene AF_OFF overrides replaced=%zu mode=%u",
                        id, replaced_af_off, replacement_af_mode);
            }
        } else {
            ALOGW("QuarkHAL3StaticV121: camera=%d no non-OFF advertised AF mode; scene table unchanged", id);
        }
    }
    // This list describes actual keys in this copy, not guessed request/result support.
    std::vector<int32_t> keys;
    for (size_t i = 0; i < get_camera_metadata_entry_count(result); ++i) {
        camera_metadata_ro_entry_t entry{};
        if (get_camera_metadata_ro_entry(result, i, &entry) != 0) { ok = false; break; }
        if (entry.tag < 0x80000000u) keys.push_back(static_cast<int32_t>(entry.tag));
    }
    keys.push_back(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS);
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    ok &= set(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, keys.data(), keys.size()) == 0;
    if (!ok || validate_camera_metadata_structure(result, nullptr) != 0) {
        free_camera_metadata(result); return nullptr;
    }
    return result;
}
