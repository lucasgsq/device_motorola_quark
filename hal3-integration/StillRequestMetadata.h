#pragma once
#include <stdint.h>

// A single record is written before the native request. Its first member
// retains the original 32-bit submitted-frame file format.
struct QuarkHal3SubmittedRequest {
    uint32_t frame;
    uint32_t flags;
    uint32_t backend_first_frame;
};

constexpr uint32_t QUARK_HAL3_SUBMITTED_STILL = 1u;
constexpr uint32_t QUARK_HAL3_SUBMITTED_REAR_FHD_VIDEO = 1u << 1;
constexpr uint32_t QUARK_HAL3_SUBMITTED_REAR_HD_VIDEO = 1u << 2;
constexpr uint32_t QUARK_HAL3_SUBMITTED_REAR_HD60 = 1u << 3;
constexpr uint32_t QUARK_HAL3_SUBMITTED_REAR_FHD60 = 1u << 4;
constexpr uint32_t QUARK_HAL3_SUBMITTED_REAR_HD120 = 1u << 5;
constexpr uint32_t QUARK_HAL3_SUBMITTED_REAR_VIDEO =
        QUARK_HAL3_SUBMITTED_REAR_HD_VIDEO | QUARK_HAL3_SUBMITTED_REAR_FHD_VIDEO;
