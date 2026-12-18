#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>

int main(int argc, char** argv) {
    setenv("QUARK_HAL3_EVENT_ACK_TRACE_TEST", "1", 1);
    setenv("QUARK_HAL3_VFE_IOCTL_TRACE_TEST", "0", 1); // diagnóstico temporário
    setenv("QUARK_HAL3_DISABLE_CDS_TEST", "0", 1);  // teste temporário de isolamento do CDS
    setenv("QUARK_HAL3_PHOTO_PREVIEW_LEGACY_SELECTOR_TEST", "0", 1);
    setenv("QUARK_HAL3_PHOTO_PREVIEW_GEOMETRY_TEST", "1", 1);
    setenv("QUARK_HAL3_PREVIEW_MODE_PROBE_V168_TEST", "0", 1);
    setenv("QUARK_HAL3_PREVIEW_SELECTOR_FORCE_V160_TEST", "0", 1);
    setenv("QUARK_HAL3_PREVIEW_LEGACY_SELECTOR_V179_TEST", "0", 1);
    setenv("QUARK_HAL3_LEGACY_SENSOR_SELECTOR_TEST", "1", 1);
    setenv("QUARK_HAL3_NATIVE_STILL_SELECTOR_TEST", "1", 1);
    if (argc != 2 || (std::strcmp(argv[1], "--check") && std::strcmp(argv[1], "--launch"))) {
        std::fprintf(stderr, "usage: quark_camera_daemon_launcher --check|--launch\n");
        return 2;
    }
    if (getuid() != 1006 || geteuid() != 1006 || getgid() != 1006) {
        std::fprintf(stderr, "camera launcher: unexpected credentials\n");
        return 2;
    }
    if (setenv("QUARK_HAL3_DAEMON_ADAPTER_TEST", "1", 1)) return 2;
    const char* adapter = std::getenv("QUARK_HAL3_DAEMON_ADAPTER_TEST");
    const bool use_adapter = adapter && std::strcmp(adapter, "1") == 0;
    const char* legacy_selector_test =
            std::getenv("QUARK_HAL3_LEGACY_SENSOR_SELECTOR_TEST");
    const bool use_legacy_selector_test = legacy_selector_test &&
            std::strcmp(legacy_selector_test, "1") == 0;
    const char* event_ack_trace_test =
            std::getenv("QUARK_HAL3_EVENT_ACK_TRACE_TEST");
    const bool use_event_ack_trace_test = event_ack_trace_test &&
            std::strcmp(event_ack_trace_test, "1") == 0;
    const char* adapter_library =
            "/vendor/lib/libquark_camera_hal3_daemon_adapter.so";
    const char* trace_library =
            "/vendor/lib/libquark_camera_daemon_trace.so";
    const char* library = use_adapter ? adapter_library : trace_library;
    const char* vfe_trace_test = std::getenv("QUARK_HAL3_VFE_IOCTL_TRACE_TEST");
    const bool use_vfe_trace_test = vfe_trace_test &&
            std::strcmp(vfe_trace_test, "1") == 0;
    const char* preload = use_adapter &&
            (use_legacy_selector_test || use_vfe_trace_test ||
             use_event_ack_trace_test) ?
            "/vendor/lib/libquark_camera_hal3_daemon_adapter.so:/vendor/lib/libquark_camera_daemon_trace.so" :
            library;
    if (access(library, R_OK)) { std::perror(library); return 2; }
    if (use_adapter && (use_legacy_selector_test || use_vfe_trace_test || use_event_ack_trace_test) && access(trace_library, R_OK)) {
        std::perror(trace_library); return 2;
    }
    const bool check = std::strcmp(argv[1], "--check") == 0;
    const char* jpeg_route_preload =
            "/vendor/lib/libquark_hal3_jpeg_recycle.so:"
            "/vendor/lib/libquark_hal3_jpeg_route.so";
    std::string daemon_preload(preload);
    if (use_adapter && !check) {
        daemon_preload += ":";
        daemon_preload += jpeg_route_preload;
    }
    if (setenv("LD_PRELOAD", daemon_preload.c_str(), 1) ||
            (use_adapter ? unsetenv("QUARK_DAEMON_TRACE_BOOTSTRAP") :
                    setenv("QUARK_DAEMON_TRACE_BOOTSTRAP", "1", 1))) {
        std::perror("setenv preload/bootstrap"); return 2;
    }
    // --check loads only the adapter in this process; it never invokes toybox or the daemon.
    if (check) {
        void* adapter_handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
        if (adapter_handle == nullptr) {
            std::fprintf(stderr, "daemon bootstrap check: dlopen failed: %s\n", dlerror());
            return 2;
        }
        if (getuid() != 1006 || geteuid() != 1006 || getgid() != 1006) {
            std::fprintf(stderr, "daemon bootstrap check: unexpected credentials uid=%u euid=%u gid=%u\n",
                    static_cast<unsigned>(getuid()), static_cast<unsigned>(geteuid()),
                    static_cast<unsigned>(getgid()));
            return 2;
        }
        std::fprintf(stderr, "daemon bootstrap check ready: uid=%u gid=%u\n",
                static_cast<unsigned>(getuid()), static_cast<unsigned>(getgid()));
        return 0;
    }
    const char* target = "/vendor/bin/mm-qcamera-daemon";

    if (setenv("QUARK_HAL3_REQUEST_QUEUE_TEST", "1", 1) != 0) return 2;
    if (setenv("QUARK_HAL3_SESSION_RESET_TEST", "1", 1) != 0) return 2;
    if (setenv("QUARK_HAL3_QUEUE_FUTURE_SOF_TEST", "1", 1) != 0) return 2;
    if (setenv("QUARK_HAL3_REQUEST_MAP_PATH", "/data/cam/quark-hal3-request-map-rom.bin", 1) != 0) return 2;
    execl("/system/bin/linker", "/system/bin/linker", target, static_cast<char*>(nullptr));
    std::perror("exec linker");
    return 2;
}
