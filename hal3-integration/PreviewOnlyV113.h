#pragma once
#include <algorithm>
#include <vector>
#include <hardware/gralloc.h>
#include <system/camera_metadata.h>
#include <log/log.h>

// Test cap to reduce Quark ISP scaler load while retaining JPEG capture.
inline bool quark_preview_limit_exceeds_v136(int32_t width, int32_t height) {
    return width <= 0 || height <= 0 ||
            std::max(width, height) > 1280 || std::min(width, height) > 720;
}

inline bool quark_preview_only_static_v113(int camera_id, camera_metadata_t* metadata) {
    if (!metadata) return false;
    camera_metadata_entry_t configs{};
    if (find_camera_metadata_entry(metadata, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
            &configs) != 0 || configs.type != TYPE_INT32 || configs.count % 4 != 0) return false;
    std::vector<int32_t> kept_configs;
    unsigned removed_configs = 0;
    for (size_t i = 0; i < configs.count; i += 4) {
        if (configs.data.i32[i + 3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT &&
                quark_preview_limit_exceeds_v136(configs.data.i32[i + 1],
                        configs.data.i32[i + 2])) {
            ++removed_configs;
            continue;
        }
        kept_configs.insert(kept_configs.end(), configs.data.i32 + i, configs.data.i32 + i + 4);
    }
    if (kept_configs.empty()) return false;
    if (removed_configs && update_camera_metadata_entry(metadata, configs.index,
            kept_configs.data(), kept_configs.size(), nullptr) != 0) return false;

    auto filter_size_pairs = [&](uint32_t sizes_tag, uint32_t durations_tag,
            unsigned* removed) {
        camera_metadata_entry_t sizes{}, durations{};
        const int sizes_found = find_camera_metadata_entry(metadata, sizes_tag, &sizes);
        if (sizes_found != 0) return true;
        const int durations_found = find_camera_metadata_entry(metadata, durations_tag, &durations);
        if (sizes.type != TYPE_INT32 || sizes.count % 2 != 0) return false;
        if (durations_found == 0 &&
                (durations.type != TYPE_INT64 || durations.count != sizes.count / 2)) return false;
        std::vector<int32_t> kept_sizes;
        std::vector<int64_t> kept_durations;
        for (size_t i = 0; i < sizes.count; i += 2) {
            if (quark_preview_limit_exceeds_v136(sizes.data.i32[i], sizes.data.i32[i + 1])) {
                ++*removed;
                continue;
            }
            kept_sizes.insert(kept_sizes.end(), sizes.data.i32 + i, sizes.data.i32 + i + 2);
            if (durations_found == 0) kept_durations.push_back(durations.data.i64[i / 2]);
        }
        if (kept_sizes.empty() && sizes.count != 0) return false;
        if (*removed && update_camera_metadata_entry(metadata, sizes.index,
                kept_sizes.data(), kept_sizes.size(), nullptr) != 0) return false;
        if (*removed && durations_found == 0 &&
                update_camera_metadata_entry(metadata, durations.index,
                        kept_durations.data(), kept_durations.size(), nullptr) != 0) return false;
        return true;
    };
    unsigned removed_processed_sizes = 0, removed_raw_sizes = 0;
    if (!filter_size_pairs(ANDROID_SCALER_AVAILABLE_PROCESSED_SIZES,
                ANDROID_SCALER_AVAILABLE_PROCESSED_MIN_DURATIONS, &removed_processed_sizes) ||
            !filter_size_pairs(ANDROID_SCALER_AVAILABLE_RAW_SIZES,
                ANDROID_SCALER_AVAILABLE_RAW_MIN_DURATIONS, &removed_raw_sizes)) return false;

    // Preserve a usable JPEG stream for the ported app, which expects a
    // non-null snapshot size. Cap it at 720p for this scaler-load test.
    unsigned removed_jpeg_sizes = 0;
    camera_metadata_entry_t jpeg_sizes{};
    const int jpeg_sizes_found = find_camera_metadata_entry(metadata,
            ANDROID_SCALER_AVAILABLE_JPEG_SIZES, &jpeg_sizes);
    if (jpeg_sizes_found == 0) {
        if (jpeg_sizes.type != TYPE_INT32 || jpeg_sizes.count % 2 != 0) return false;
        std::vector<int32_t> kept_jpeg_sizes;
        for (size_t i = 0; i < jpeg_sizes.count; i += 2) {
            if (quark_preview_limit_exceeds_v136(jpeg_sizes.data.i32[i],
                    jpeg_sizes.data.i32[i + 1])) {
                ++removed_jpeg_sizes;
                continue;
            }
            kept_jpeg_sizes.insert(kept_jpeg_sizes.end(), jpeg_sizes.data.i32 + i,
                    jpeg_sizes.data.i32 + i + 2);
        }
        if (kept_jpeg_sizes.empty()) return false;
        if (removed_jpeg_sizes && update_camera_metadata_entry(metadata, jpeg_sizes.index,
                kept_jpeg_sizes.data(), kept_jpeg_sizes.size(), nullptr) != 0) return false;
    }
    auto remove_oversize_durations = [&](uint32_t tag, unsigned* removed) {
        camera_metadata_entry_t entry{};
        const int found = find_camera_metadata_entry(metadata, tag, &entry);
        if (found != 0) return true;
        if (entry.type != TYPE_INT64 || entry.count % 4 != 0) return false;
        std::vector<int64_t> kept;
        for (size_t i = 0; i < entry.count; i += 4) {
            if (quark_preview_limit_exceeds_v136(
                    static_cast<int32_t>(entry.data.i64[i + 1]),
                    static_cast<int32_t>(entry.data.i64[i + 2]))) {
                ++*removed;
                continue;
            }
            kept.insert(kept.end(), entry.data.i64 + i, entry.data.i64 + i + 4);
        }
        return !*removed || update_camera_metadata_entry(metadata, entry.index,
                kept.data(), kept.size(), nullptr) == 0;
    };
    unsigned removed_min = 0, removed_stall = 0;
    if (!remove_oversize_durations(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, &removed_min) ||
            !remove_oversize_durations(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, &removed_stall)) return false;
    ALOGI("QuarkHAL3PreviewLimitV136: camera=%d limit=1280x720 removed_configs=%u processed_sizes=%u raw_sizes=%u jpeg_sizes_removed=%u min_durations=%u stall_durations=%u",
            camera_id, removed_configs, removed_processed_sizes, removed_raw_sizes, removed_jpeg_sizes,
            removed_min, removed_stall);
    return validate_camera_metadata_structure(metadata, nullptr) == 0;
}
