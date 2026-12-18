#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <mutex>

using QuarkBusV37 = int (*)(void*, void*);
using QuarkTraceV37 = void (*)(const char*, ...);
inline bool quark_sensor_bridge_v37_enabled() {
    const char* value = std::getenv("QUARK_HAL3_SENSOR_RESULT_BRIDGE_TEST");
    return value && std::strcmp(value, "1") == 0;
}

struct QuarkSensorStateV49 {
    std::mutex mutex;
    uint32_t session=0;
    bool present=false,native_exposure=false,native_iso=false;
    int64_t exposure=0;int32_t iso=0;
};
inline QuarkSensorStateV49& quark_sensor_state_v49() {
    static QuarkSensorStateV49 state;return state;
}
inline bool quark_sensor_reset_v49(uint32_t session) {
    auto& state=quark_sensor_state_v49();std::lock_guard<std::mutex> lock(state.mutex);
    if(!state.present || state.session!=session)return false;
    state.session=0;state.present=false;state.native_exposure=false;state.native_iso=false;
    state.exposure=0;state.iso=0;return true;
}
// Legacy cam_3a_params begins with float exposure seconds, then integer ISO.
// These are observed backend values, not fabricated ranges or gain-derived ISO.
inline void quark_sensor_bridge_v37(QuarkBusV37 real, void* module,
        const uint32_t* header, const unsigned char* bytes, unsigned count,
        bool trace, QuarkTraceV37 logger) {
    if (!quark_sensor_bridge_v37_enabled()) return;
    auto& state=quark_sensor_state_v49();
    int64_t exposure = 0;
    int32_t iso = 0;
    if (header[1] != 3 && header[1] != 16 && header[1] != 53 && header[1] != 54) return;
    {
        std::lock_guard<std::mutex> guard(state.mutex);
        if (!state.present || state.session != header[0]) {
            if (header[1] == 3) return; // No backend observation for this session yet.
            state.present = true; state.session = header[0];
            state.exposure = 0; state.iso = 0;
            state.native_exposure = false; state.native_iso = false;
        }
        if (header[1] == 53) { state.native_iso = true; return; }
        if (header[1] == 54) { state.native_exposure = true; return; }
        if (header[1] == 16 && header[2] == 72 && count == 72) {
            float seconds = 0;
            int32_t reported_iso = 0;
            std::memcpy(&seconds, bytes, 4);
            std::memcpy(&reported_iso, bytes + 4, 4);
            // Sanity bounds guard corruption; they are not advertised sensor limits.
            if (std::isfinite(seconds) && seconds > 0 && seconds <= 10) {
                const int64_t nanoseconds = static_cast<int64_t>(std::llround(static_cast<double>(seconds) * 1000000000.0));
                if (nanoseconds > 0) {
                    state.exposure = nanoseconds;
                    if (reported_iso > 0 && reported_iso <= 1048576) state.iso = reported_iso;
                }
            }
        }
        if (!state.native_exposure) exposure = state.exposure;
        if (!state.native_iso) iso = state.iso;
    }
    if (header[1] != 3 && header[1] != 16) return;
    if (exposure > 0) {
        // Installed OEM bus 54 -> vendor tag 128 -> ANDROID_SENSOR_EXPOSURE_TIME.
        uint32_t message[4] = {header[0], 54u, 8u,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&exposure))};
        const int result = real(module, message);
        if (trace) logger("sensor_bridge_v37 session=%u exposure_ns=%lld rc=%d\n",
                header[0], static_cast<long long>(exposure), result);
    }
    if (iso > 0) {
        // Installed OEM bus 53 -> vendor tag 130 -> ANDROID_SENSOR_SENSITIVITY.
        uint32_t message[4] = {header[0], 53u, 4u,
                static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&iso))};
        const int result = real(module, message);
        if (trace) logger("sensor_bridge_v37 session=%u reported_iso=%d rc=%d\n", header[0], iso, result);
    }
}
