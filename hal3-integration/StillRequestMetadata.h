#pragma once
#include <stdint.h>

// A single record is written before the native request. Its first member
// retains the original 32-bit submitted-frame file format.
struct QuarkHal3SubmittedRequest {
    uint32_t frame;
    uint32_t flags;
};

constexpr uint32_t QUARK_HAL3_SUBMITTED_STILL = 1u;
