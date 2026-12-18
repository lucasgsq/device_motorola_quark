#include <android/log.h>
#include <atomic>
#include <cstdarg>
#include <mutex>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
constexpr const char* tag = "QuarkHal3DaemonTrace";
std::atomic<unsigned> queries{0};
std::atomic<unsigned> events{0};
void* original(const char* library, const char* symbol) {
    void* handle = dlopen(library, RTLD_NOW | RTLD_NOLOAD);
    if (!handle) {
        __android_log_print(ANDROID_LOG_ERROR, tag, "resolve failed: %s", library);
        return nullptr;
    }
    void* address = dlsym(handle, symbol);
    dlclose(handle);
    return address;
}
uint32_t word(const void* pointer, unsigned offset) {
    uint32_t result;
    std::memcpy(&result, static_cast<const unsigned char*>(pointer) + offset, 4);
    return result;
}
}

// ARM32 argument slots verified against the installed CPP function.
namespace {
struct RequestedFrame {
    bool present = false;
    uint32_t session = 0, sof = 0, android_frame = 0, count = 0;
    uint32_t streams[8]{};
    uint32_t queried_mask = 0;
};
RequestedFrame requested_frames[32];
std::mutex requested_frames_mutex;
bool have_assigned_sof = false;
uint32_t last_assigned_session = 0, last_assigned_sof = 0;
bool queue_test_enabled();
bool have_observed_sof = false;
uint32_t observed_session = 0, observed_sof = 0;
void observe_cpp_frame(uint32_t identity, uint32_t sof) {
    if (!queue_test_enabled()) return;
    std::lock_guard<std::mutex> lock(requested_frames_mutex);
    const uint32_t session = identity >> 16;
    if (!have_observed_sof || session != observed_session || static_cast<int32_t>(sof - observed_sof) > 0) {
        have_observed_sof = true; observed_session = session; observed_sof = sof;
    }
}
bool queue_test_enabled() {
    const char* enabled = std::getenv("QUARK_HAL3_REQUEST_QUEUE_TEST");
    return enabled && std::strcmp(enabled, "1") == 0;
}
void remember_requested_frame(void* event) {
    if (!queue_test_enabled() || !event) return;
    const auto payload = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(event, 20)));
    if (!payload) return;
    const uint32_t count = word(payload, 4);
    const auto entries = reinterpret_cast<const unsigned char*>(static_cast<uintptr_t>(word(payload, 8)));
    if (!entries || count > 256) return;
    uint32_t version = 0, android_frame = 0;
    const void* selection = nullptr;
    bool have_frame = false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto entry = entries + i * 8;
        const auto data = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(entry, 4)));
        if (!data) continue;
        switch (word(entry, 0)) {
            case 0: version = word(data, 0); break;
            case 93: android_frame = word(data, 0); have_frame = true; break;
            case 145: selection = data; break;
        }
    }
    if (version != 3 || !have_frame || !selection) return;
    const uint32_t stream_count = word(selection, 0);
    if (!stream_count || stream_count > 8) return;
    unsigned delay = 0;
    if (const char* value = std::getenv("QUARK_HAL3_REQUEST_QUEUE_DELAY")) {
        const int parsed = std::atoi(value);
        if (parsed >= 0 && parsed <= 4) delay = static_cast<unsigned>(parsed);
    }
    RequestedFrame entry;
    entry.present = true;
    entry.session = word(event, 4) >> 16;
    entry.sof = word(event, 16) + delay;
    entry.android_frame = android_frame;
    entry.count = stream_count;
    for (unsigned i = 0; i < stream_count; ++i) entry.streams[i] = word(selection, 4 + i * 4);
    {
        std::lock_guard<std::mutex> lock(requested_frames_mutex);
        // Multiple batches can arrive during one SOF. Reserve a distinct frame
        // instead of overwriting the previous request in that slot.
        if (have_assigned_sof && last_assigned_session == entry.session &&
                static_cast<int32_t>(entry.sof - last_assigned_sof) <= 0) {
            entry.sof = last_assigned_sof + 1;
        }
        have_assigned_sof = true;
        last_assigned_session = entry.session;
        last_assigned_sof = entry.sof;
        requested_frames[entry.sof % 32] = entry;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "queue_timing android=%u assigned=%u observed=%u comparable=%u stale=%u",
                entry.android_frame, entry.sof, observed_sof,
                have_observed_sof && observed_session == entry.session,
                have_observed_sof && observed_session == entry.session &&
                    static_cast<int32_t>(entry.sof - observed_sof) <= 0);
    }
    const char* map_path = std::getenv("QUARK_HAL3_REQUEST_MAP_PATH");
    constexpr const char* map_prefix = "/data/vendor/camera/quark-hal3-request-map-";
    if (map_path && std::strncmp(map_path, map_prefix, std::strlen(map_prefix)) == 0) {
        static int map_fd = open(map_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (map_fd >= 0) {
            const uint32_t record[] = {0x51484d31u, entry.session, entry.sof, entry.android_frame};
            if (write(map_fd, record, sizeof(record)) != static_cast<ssize_t>(sizeof(record))) {
                __android_log_print(ANDROID_LOG_ERROR, tag, "queue map write failed: %s", std::strerror(errno));
            }
        } else {
            __android_log_print(ANDROID_LOG_ERROR, tag, "queue map open failed: %s", std::strerror(errno));
        }
    }
    __android_log_print(ANDROID_LOG_INFO, tag,
            "queue_record session=%u sof=%u android_frame=%u streams=%u delay=%u",
            entry.session, entry.sof, entry.android_frame, entry.count, delay);
}
bool is_requested_stream(uint32_t identity, uint32_t sof, uint32_t stream) {
    if (!queue_test_enabled()) return false;
    std::lock_guard<std::mutex> lock(requested_frames_mutex);
    auto& entry = requested_frames[sof % 32];
    if (!entry.present || entry.sof != sof || entry.session != identity >> 16) return false;
    for (unsigned i = 0; i < entry.count; ++i) {
        if (entry.streams[i] != stream) continue;
        // A validity lookup does not dequeue a request. Linked hardware paths
        // can query the same SOF/stream more than once, as in the Shamu CPP.
        const bool first_query = !(entry.queried_mask & (1u << i));
        entry.queried_mask |= 1u << i;
        if (first_query) __android_log_print(ANDROID_LOG_INFO, tag,
                "queue_match sof=%u stream=%u android_frame=%u", sof, stream, entry.android_frame);
        return true;
    }
    return false;
}
}

extern "C" int cpp_module_get_frame_valid(void* module, uint32_t identity,
        uint32_t arg2, uint32_t arg3, uint32_t arg4, uint32_t stream_type) {
    using Fn = int (*)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_cpp_module.so", "cpp_module_get_frame_valid"));
    if (!real) return 0;
    observe_cpp_frame(identity, arg2);
    const int vendor_result = real(module, identity, arg2, arg3, arg4, stream_type);
    const bool selected = is_requested_stream(identity, arg2, arg3);
    const int result = selected ? 1 : vendor_result;
    if (selected && module) {
        using GetParams = int (*)(void*, uint32_t, void**, void**);
        static GetParams get_params = reinterpret_cast<GetParams>(original(
                "libmmcamera2_cpp_module.so", "cpp_module_get_params_for_identity"));
        void* session = nullptr;
        void* stream = nullptr;
        const auto control = reinterpret_cast<void*>(static_cast<uintptr_t>(word(module, 0x20)));
        if (get_params && control && get_params(control, identity, &session, &stream) == 0 && stream) {
            const uint32_t enabled = word(stream, 0x1f48);
            const uint32_t skip = word(stream, 0x1f4c);
            const uint32_t offset = word(stream, 0x1f50);
            float output_fps = 0, input_fps = 0;
            std::memcpy(&output_fps, static_cast<unsigned char*>(stream) + 0x1f54, 4);
            std::memcpy(&input_fps, static_cast<unsigned char*>(stream) + 0x1f58, 4);
            const bool predicted_skip = enabled && skip < 1000 && (arg2 - offset) % (skip + 1) != 0;
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "cpp_selected_rate sof=%u identity=%#x enabled=%u skip=%u offset=%u input=%.2f output=%.2f predicted_skip=%u",
                    arg2, identity, enabled, skip, offset, input_fps, output_fps, predicted_skip);
        }
    }
    if (queries.fetch_add(1) < 256) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "valid_query identity=%#x a2=%u a3=%u a4=%u stream_type=%u result=%d",
                identity, arg2, arg3, arg4, stream_type, result);
    }
    return result;
}

extern "C" void* iface_util_get_session_by_id(void* iface, uint32_t session_id) {
    using Fn = void* (*)(void*, uint32_t);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_util_get_session_by_id"));
    static std::atomic<unsigned> calls{0};
    const unsigned sequence = calls.fetch_add(1);
    void* result = real ? real(iface, session_id) : nullptr;
    if (sequence < 96) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_session_lookup_v155 call=%u iface=%p session_id=%#x "
                "result=%p caller=%p real=%d",
                sequence, iface, session_id, result,
                __builtin_return_address(0), real != nullptr);
    }
    return result;
}

extern "C" int iface_streamon_to_thread(
        void* iface, uint32_t arg1, uint32_t session_id, void* arg3,
        void* stream_context) {
    using Fn = int (*)(void*, uint32_t, uint32_t, void*, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_streamon_to_thread"));
    static std::atomic<unsigned> calls{0};
    const unsigned sequence = calls.fetch_add(1);
    const uint32_t nested14 = stream_context ? word(stream_context, 0x14) : 0;
    const int result = real
            ? real(iface, arg1, session_id, arg3, stream_context) : -1;
    if (sequence < 32 || result < 0) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_streamon_thread_v188 call=%u iface=%p arg1=%#x "
                "session_id=%#x arg3=%p context=%p nested14=%#x result=%d "
                "caller=%p real=%d",
                sequence, iface, arg1, session_id, arg3, stream_context,
                nested14, result, __builtin_return_address(0), real != nullptr);
    }
    return result;
}

extern "C" int iface_util_get_user_streams_by_bundle(
        uintptr_t iface, uint32_t bundle_id, uintptr_t streams_out, uint32_t arg3) {
    using Fn = int (*)(uintptr_t, uint32_t, uintptr_t, uint32_t);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so",
            "iface_util_get_user_streams_by_bundle"));
    static std::atomic<unsigned> calls{0};
    const unsigned sequence = calls.fetch_add(1);
    if (!real) {
        __android_log_print(ANDROID_LOG_ERROR, tag,
                "iface_user_streams_v191 resolve_failed");
        return -1;
    }
    const int result = real(iface, bundle_id, streams_out, arg3);
    if (sequence < 128 || result < 0) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_user_streams_v191 call=%u iface=%p bundle=%#x "
                "streams_out=%p arg3=%#x rc=%d",
                sequence, reinterpret_cast<void*>(iface), bundle_id,
                reinterpret_cast<void*>(streams_out), arg3, result);
    }
    return result;
}

extern "C" int iface_streamon(
        uint32_t arg0, uint32_t arg1, uint32_t arg2, uint32_t arg3, uint32_t arg4) {
    using Fn = int (*)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_streamon"));
    static std::atomic<unsigned> calls{0};
    const unsigned sequence = calls.fetch_add(1);
    void* object = reinterpret_cast<void*>(static_cast<uintptr_t>(arg4));
    const uint32_t nested = object ? word(object, 0x14) : 0;

    if (sequence < 128) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_streamon_entry_v159 call=%u args=%#x,%#x,%#x,%#x,%#x nested14=%#x "
                "caller=%p real=%d",
                sequence, arg0, arg1, arg2, arg3, arg4, nested,
                __builtin_return_address(0), real != nullptr);
    }
    if (!real) return -1;
    if (!object || !nested) {
        Dl_info caller_info = {};
        const void* caller = __builtin_return_address(0);
        const bool caller_resolved = dladdr(caller, &caller_info) != 0;
        const uintptr_t caller_pc = reinterpret_cast<uintptr_t>(caller);
        const uintptr_t symbol_pc = caller_resolved && caller_info.dli_saddr
                ? reinterpret_cast<uintptr_t>(caller_info.dli_saddr) : 0;
        const unsigned long caller_offset =
                symbol_pc && caller_pc >= symbol_pc
                ? static_cast<unsigned long>(caller_pc - symbol_pc) : 0;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_streamon_probe_v187 invalid context arg4=%#x nested14=%#x "
                "caller=%p module=%s symbol=%s offset=%#lx action=reject rc=-22",
                arg4, nested, caller,
                caller_resolved && caller_info.dli_fname
                        ? caller_info.dli_fname : "(unknown)",
                caller_resolved && caller_info.dli_sname
                        ? caller_info.dli_sname : "(unknown)",
                caller_offset);
        return -22;
    }

    const int result = real(arg0, arg1, arg2, arg3, arg4);
    if (result < 0) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_streamon_return_v159 call=%u rc=%d", sequence, result);
    }
    if (sequence < 128 || result < 0) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_streamon_result_v189 call=%u rc=%d "
                "args=%#x,%#x,%#x,%#x,%#x nested14=%#x",
                sequence, result, arg0, arg1, arg2, arg3, arg4, nested);
    }
    return result;
}

extern "C" int mct_port_send_event_to_peer(void* port, void* event) {
    using Fn = int (*)(void*, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "liboemcamera.so", "mct_port_send_event_to_peer"));
    if (!real) return 0;
    // Installed ARM32 MCT layout: type, identity, direction, module event.
    const bool mct_event_probe = event && word(event, 0) == 2;
    const bool watched = mct_event_probe && word(event, 12) == 0x4e;
    static std::atomic<unsigned> cds_trace_v150{0};
    if (watched) {
        const unsigned seq = cds_trace_v150.fetch_add(1);
        if (seq < 40) {
            const void* payload = reinterpret_cast<const void*>(
                    static_cast<uintptr_t>(word(event, 20)));
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "cds_event_v150 seq=%u port=%p identity=%#x frame=%u payload=%p "
                    "p0=%#x p1=%#x p2=%#x p3=%#x p4=%#x p5=%#x "
                    "p6=%#x p7=%#x p8=%#x p9=%#x p10=%#x p11=%#x",
                    seq, port, word(event, 4), word(event, 16), payload,
                    payload ? word(payload, 0) : 0, payload ? word(payload, 4) : 0,
                    payload ? word(payload, 8) : 0, payload ? word(payload, 12) : 0,
                    payload ? word(payload, 16) : 0, payload ? word(payload, 20) : 0,
                    payload ? word(payload, 24) : 0, payload ? word(payload, 28) : 0,
                    payload ? word(payload, 32) : 0, payload ? word(payload, 36) : 0,
                    payload ? word(payload, 40) : 0, payload ? word(payload, 44) : 0);
        }
    }
    const bool frame_event = mct_event_probe &&
            (word(event, 12) == 0x22 || word(event, 12) == 0x37);
    const uint32_t direction_before = mct_event_probe ? word(event, 8) : 0;
    void* peer = nullptr;
    void* callback = nullptr;
    if (mct_event_probe && port) {
        std::memcpy(&peer, static_cast<unsigned char*>(port) + 0x38, sizeof(peer));
        if (peer) std::memcpy(&callback, static_cast<unsigned char*>(peer) + 0x40, sizeof(callback));
    }
    const uint32_t frame_type = frame_event ? word(event, 12) : 0;
    const auto frame_payload = frame_event ? reinterpret_cast<const void*>(
            static_cast<uintptr_t>(word(event, 20))) : nullptr;
    const uint32_t source_frame = frame_payload ? word(frame_payload, 0x38) : 0;
    static std::atomic<unsigned> mct_peer_probe_v190_count{0};
    const bool mct_peer_probe_v190_event = event && word(event, 12) == 18;
    const unsigned mct_peer_probe_v190_seq = mct_peer_probe_v190_event
            ? mct_peer_probe_v190_count.fetch_add(1) : 64;
    const void* mct_peer_probe_v190_peer =
            mct_peer_probe_v190_event && port
            ? reinterpret_cast<const void*>(word(port, 56)) : nullptr;
    const void* mct_peer_probe_v190_callback =
            mct_peer_probe_v190_peer
            ? reinterpret_cast<const void*>(word(mct_peer_probe_v190_peer, 64)) : nullptr;
    if (mct_peer_probe_v190_seq < 64) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "mct_peer_probe_v190 enter seq=%u port=%p peer=%p peer_event_func=%p "
                "event0=%#x identity=%#x direction=%#x module_event=%#x",
                mct_peer_probe_v190_seq, port, mct_peer_probe_v190_peer,
                mct_peer_probe_v190_callback, word(event, 0), word(event, 4),
                word(event, 8), word(event, 12));
    }
    const int result = real(port, event);
    if (mct_peer_probe_v190_seq < 64) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "mct_peer_probe_v190 return seq=%u rc=%d",
                mct_peer_probe_v190_seq, result);
    }

    const uint32_t probe_type = event ? word(event, 0) : 0;
    const uint32_t probe_subtype = event ? word(event, 12) : 0;
    const bool probe_event = event && probe_type < 16 && probe_subtype < 256;
    static std::atomic<unsigned> mct_event_probe_counts[4096]{};
    const size_t probe_index = probe_event ? probe_type * 256 + probe_subtype : 0;
    if (probe_event && !(probe_type == 2 &&
            (probe_subtype == 0x22 || probe_subtype == 0x37)) &&
            mct_event_probe_counts[probe_index].fetch_add(1) < 2) {
        const char* source_name = "?";
        const char* peer_name = "?";
        if (port) std::memcpy(&source_name,
                static_cast<unsigned char*>(port) + 0x10, sizeof(source_name));
        if (peer) std::memcpy(&peer_name,
                static_cast<unsigned char*>(peer) + 0x10, sizeof(peer_name));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "mct_event_probe_v154 type=%u subtype=%#x identity=%#x direction=%u "
                "w4=%#x w5=%#x source=%.48s peer=%.48s peer_present=%d rc=%d",
                probe_type, probe_subtype, word(event, 4), direction_before,
                word(event, 16), word(event, 20),
                source_name ? source_name : "?", peer_name ? peer_name : "?",
                peer != nullptr, result);
    }
    static std::atomic<unsigned> frame_routes{0};
    if (frame_event && frame_routes.fetch_add(1) < 768) {
        const char* source = nullptr;
        const char* destination = nullptr;
        if (port) std::memcpy(&source, static_cast<unsigned char*>(port) + 0x10, sizeof(source));
        if (peer) std::memcpy(&destination, static_cast<unsigned char*>(peer) + 0x10, sizeof(destination));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "buffer_route sof=%u type=%#x %.64s->%.64s identity=%#x direction=%u rc=%d",
                source_frame, frame_type, source ? source : "?", destination ? destination : "?",
                word(event, 4), direction_before, result);
    }
    if (watched && events.fetch_add(1) < 64) {
        const uint32_t address = word(event, 20);
        const void* payload = reinterpret_cast<const void*>(static_cast<uintptr_t>(address));
        const auto port_name = [](void* object) -> const char* {
            if (!object) return "(null)";
            const char* name = nullptr;
            std::memcpy(&name, static_cast<unsigned char*>(object) + 0x10, sizeof(name));
            return name ? name : "(unnamed)";
        };
        Dl_info location{};
        if (callback) dladdr(callback, &location);
        const uintptr_t offset = location.dli_fbase
                ? reinterpret_cast<uintptr_t>(callback) - reinterpret_cast<uintptr_t>(location.dli_fbase) : 0;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "route %.64s -> %.64s direction=%u->%u callback=%s+%#x",
                port_name(port), port_name(peer), direction_before, word(event, 8),
                location.dli_fname ? location.dli_fname : "?", static_cast<unsigned>(offset));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "request_event identity=%#x direction=%u rc=%d payload=%p w0=%u w1=%u w2=%u w3=%u answer=%u",
                word(event, 4), word(event, 8), result, payload,
                payload ? word(payload, 0) : 0, payload ? word(payload, 4) : 0,
                payload ? word(payload, 8) : 0, payload ? word(payload, 12) : 0,
                payload ? word(payload, 44) : 0);
    }
    return result;
}

// Used only by the explicit temporary launcher. No bootstrap on normal loading.
__attribute__((constructor)) static void quark_trace_bootstrap() {
    const char* enabled = std::getenv("QUARK_DAEMON_TRACE_BOOTSTRAP");
    if (!enabled || std::strcmp(enabled, "1") != 0) return;
    auto fail = [](const char* stage) {
        std::fprintf(stderr, "daemon bootstrap %s: %s\n", stage, std::strerror(errno));
        _exit(125);
    };
    if (getuid() != 0 || geteuid() != 0) { errno = EPERM; fail("requires root"); }
    const gid_t groups[] = {1000, 1003, 1004, 1021, 3003};
    if (prctl(PR_SET_KEEPCAPS, 1L, 0L, 0L, 0L)) fail("keepcaps");
    if (setgroups(sizeof(groups) / sizeof(groups[0]), groups)) fail("groups");
    if (setgid(1006) || setuid(1006)) fail("uid/gid");
    __user_cap_header_struct header{};
    header.version = _LINUX_CAPABILITY_VERSION_3;
    __user_cap_data_struct caps[2]{};
    caps[0].permitted = caps[0].effective = 1u << CAP_SYS_NICE;
    if (syscall(__NR_capset, &header, caps)) fail("capset");
    if (prctl(PR_SET_KEEPCAPS, 0L, 0L, 0L, 0L)) fail("clear keepcaps");
    // /proc/thread-self is unavailable on the Quark 3.10 kernel.
    const int fd = open("/proc/self/attr/current", O_WRONLY | O_CLOEXEC);
    if (fd < 0) fail("open SELinux context");
    constexpr char context[] = "u:r:mm-qcamerad:s0";
    const ssize_t written = write(fd, context, sizeof(context) - 1);
    const int saved_errno = errno;
    close(fd);
    errno = saved_errno;
    if (written != static_cast<ssize_t>(sizeof(context) - 1)) fail("set SELinux context");
    unsetenv("QUARK_DAEMON_TRACE_BOOTSTRAP");
    __android_log_print(ANDROID_LOG_INFO, tag,
            "bootstrap ready: uid=%u gid=%u CAP_SYS_NICE context=mm-qcamerad",
            static_cast<unsigned>(getuid()), static_cast<unsigned>(getgid()));
}

namespace {
std::atomic<unsigned> batches{0};
void trace_super_batch(const char* stage, void* event) {
    if (event && std::strcmp(stage, "iface") == 0) remember_requested_frame(event);
    if (!event || batches.fetch_add(1) >= 32) return;
    const auto payload = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(event, 20)));
    if (!payload) return;
    // Layout read by installed cpp_module_handle_sof_set_parm_event.
    const uint32_t count = word(payload, 4);
    const auto entries = reinterpret_cast<const unsigned char*>(static_cast<uintptr_t>(word(payload, 8)));
    __android_log_print(ANDROID_LOG_INFO, tag,
            "super_batch stage=%s identity=%#x header0=%u sof=%u count=%u",
            stage, word(event, 4), word(payload, 0), word(event, 16), count);
    if (!entries || count > 256) return;
    for (uint32_t i = 0; i < count; ++i) {
        const auto entry = entries + i * 8;
        const uint32_t type = word(entry, 0);
        const auto data = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(entry, 4)));
        if (type == 0 || type == 93 || type == 145) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "super_key stage=%s tag=%u value=%u stream0=%u stream1=%u",
                    stage, type, data ? word(data, 0) : 0,
                    data && type == 145 ? word(data, 4) : 0,
                    data && type == 145 ? word(data, 8) : 0);
        }
    }
}
}

extern "C" int cpp_module_handle_sof_set_parm_event(void* module, void* event) {
    using Fn = int (*)(void*, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_cpp_module.so", "cpp_module_handle_sof_set_parm_event"));
    if (!real) return -1;
    trace_super_batch("cpp", event);
    return real(module, event);
}

extern "C" int iface_set_super_param(void* iface, void* port,
        uint32_t session, uint32_t stream, void* event) {
    using Fn = int (*)(void*, void*, uint32_t, uint32_t, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_set_super_param"));
    if (!real) return -1;
    trace_super_batch("iface", event);
    return real(iface, port, session, stream, event);
}

extern "C" int isp_util_convert_set_parm_event_type(uint32_t type, uint32_t* mapped, uint32_t* size) {
    using Fn = int (*)(uint32_t, uint32_t*, uint32_t*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_isp_modules.so", "isp_util_convert_set_parm_event_type"));
    if (!real) return 0;
    const int result = real(type, mapped, size);
    if (type == 0 || type == 93 || type == 145) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "isp_param_map tag=%u rc=%d mapped=%u size=%u",
                type, result, mapped ? *mapped : 0, size ? *size : 0);
    }
    return result;
}

extern "C" int mct_module_send_event(void* module, void* event) {
    using Fn = int (*)(void*, void*);
    static Fn real = reinterpret_cast<Fn>(original("liboemcamera.so", "mct_module_send_event"));
    if (!real) return 0;
    const bool watched = event && word(event, 0) == 2 && word(event, 12) == 0x4e;
    const int result = real(module, event);
    static std::atomic<unsigned> module_events{0};
    if (watched && module_events.fetch_add(1) < 64) {
        const char* name = nullptr;
        if (module) std::memcpy(&name, static_cast<unsigned char*>(module) + 0x10, sizeof(name));
        const auto payload = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(event, 20)));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "module_query module=%.64s identity=%#x direction=%u rc=%d answer=%u",
                name ? name : "?", word(event, 4), word(event, 8), result,
                payload ? word(payload, 44) : 0);
    }
    return result;
}

namespace {
using TraverseCallback = int (*)(void*, void*);
struct RouteVisitor { TraverseCallback callback; void* event; };
std::atomic<unsigned> route_visits{0};
using PeerCallback = int (*)(void*, void*);
struct PeerHook { void* port = nullptr; PeerCallback original = nullptr; };
PeerHook peer_hooks[16];
std::mutex peer_hook_mutex;
std::atomic<unsigned> direct_queries{0};
int trace_direct_peer(void* peer, void* event) {
    PeerCallback original_callback = nullptr;
    {
        std::lock_guard<std::mutex> lock(peer_hook_mutex);
        for (const auto& hook : peer_hooks) {
            if (hook.port == peer) { original_callback = hook.original; break; }
        }
    }
    if (!original_callback) return 0;
    const bool watched = event && word(event, 0) == 2 && word(event, 12) == 0x4e;
    const int result = original_callback(peer, event);
    if (watched && direct_queries.fetch_add(1) < 64) {
        const char* name = nullptr;
        std::memcpy(&name, static_cast<unsigned char*>(peer) + 0x10, sizeof(name));
        const auto payload = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(event, 20)));
        Dl_info location{};
        dladdr(reinterpret_cast<void*>(original_callback), &location);
        const uintptr_t offset = location.dli_fbase ? reinterpret_cast<uintptr_t>(original_callback)
                - reinterpret_cast<uintptr_t>(location.dli_fbase) : 0;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "direct_peer_result port=%.64s callback=%s+%#x identity=%#x rc=%d answer=%u",
                name ? name : "?", location.dli_fname ? location.dli_fname : "?",
                static_cast<unsigned>(offset), word(event, 4), result,
                payload ? word(payload, 44) : 0);
    }
    return result;
}
void observe_direct_peer(void* port) {
    if (!port) return;
    void* peer = nullptr;
    std::memcpy(&peer, static_cast<unsigned char*>(port) + 0x38, sizeof(peer));
    if (!peer) return;
    auto* callback_slot = reinterpret_cast<PeerCallback*>(static_cast<unsigned char*>(peer) + 0x40);
    std::lock_guard<std::mutex> lock(peer_hook_mutex);
    const PeerCallback current = __atomic_load_n(callback_slot, __ATOMIC_ACQUIRE);
    if (!current || current == trace_direct_peer) return;
    for (auto& hook : peer_hooks) {
        if (!hook.port || hook.port == peer) {
            hook = {peer, current};
            __atomic_store_n(callback_slot, trace_direct_peer, __ATOMIC_RELEASE);
            return;
        }
    }
}
int trace_iface_route_candidate(void* port, void* argument) {
    auto* visit = static_cast<RouteVisitor*>(argument);
    const auto event = visit->event;
    if (port && event && route_visits.fetch_add(1) < 16) {
        const auto private_data = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(port, 0x3c)));
        const char* name = nullptr;
        std::memcpy(&name, static_cast<unsigned char*>(port) + 0x10, sizeof(name));
        const uint32_t direction = word(port, 0x34);
        __android_log_print(ANDROID_LOG_INFO, tag,
                "iface_candidate port=%.64s direction=%u target=%#x active=%u",
                name ? name : "?", direction, word(event, 4), private_data ? word(private_data, 8) : 0);
        if (private_data && direction == 2 && word(private_data, 8) != 0) {
            // Installed iface callback checks eight inline records, stride 0x414.
            for (unsigned slot = 0; slot < 8; ++slot) {
                const auto record = static_cast<const unsigned char*>(private_data) + slot * 0x414;
                const uint32_t session = word(record, 0x1c);
                const uint32_t stream = word(record, 0x20);
                if (!stream) continue;
                const uint32_t identity = (session << 16) | (stream & 0xffff);
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "iface_inline_link slot=%u session=%u stream=%#x identity=%#x target=%#x match=%u",
                        slot, session, stream, identity, word(event, 4), identity == word(event, 4));
            }
        }
        if (private_data && direction == 1) {
            for (unsigned offset = 0x18; offset <= 0x34; offset += 4) {
                const auto record = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(private_data, offset)));
                if (!record) continue;
                const uint32_t session = word(record, 4);
                const uint32_t stream = word(record, 8);
                const uint32_t identity = (session << 16) | (stream & 0xffff);
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "iface_link slot=%u session=%u stream=%#x identity=%#x match=%u",
                        (offset - 0x18) / 4, session, stream, identity, identity == word(event, 4));
            }
        }
    }
    // Observe the indirect call without changing its arguments or return value.
    // This callback slot exists only in the temporary daemon's heap.
    if (port) observe_direct_peer(port);
    return visit->callback(port, event);
}
}

extern "C" int mct_list_traverse(void* list, TraverseCallback callback, void* argument) {
    using Fn = int (*)(void*, TraverseCallback, void*);
    static Fn real = reinterpret_cast<Fn>(original("liboemcamera.so", "mct_list_traverse"));
    if (!real) return 0;
    Dl_info location{};
    if (callback && dladdr(reinterpret_cast<void*>(callback), &location) && location.dli_fbase) {
        const uintptr_t offset = (reinterpret_cast<uintptr_t>(callback)
                - reinterpret_cast<uintptr_t>(location.dli_fbase)) & ~uintptr_t(1);
        // Callback layout verified in the installed XT1225 iface blob.
        if (offset == 0x57e4 && location.dli_fname &&
                std::strstr(location.dli_fname, "libmmcamera2_iface_modules.so") && argument &&
                word(argument, 0) == 2 && word(argument, 12) == 0x4e) {
            RouteVisitor visit{callback, argument};
            return real(list, trace_iface_route_candidate, &visit);
        }
    }
    return real(list, callback, argument);
}

extern "C" void* cpp_module_get_divert_info(const uint32_t* identities, uint32_t count, void* table) {
    using Fn = void* (*)(const uint32_t*, uint32_t, void*);
    static Fn real = reinterpret_cast<Fn>(original("libmmcamera2_cpp_module.so", "cpp_module_get_divert_info"));
    if (!real) return nullptr;
    void* result = real(identities, count, table);
    if (result && identities && count == 2 && identities[0] && identities[1] &&
            identities[0] != identities[1]) {
        bool empty = true;
        for (unsigned offset = 0; offset < 28; offset += 4) empty &= word(result, offset) == 0;
        void* single = empty ? real(identities, 1, table) : nullptr;
        const bool single_ready = single && single != result && word(single, 0) > 0 &&
                word(single, 0) <= 2 && word(single, 4) != 0;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "divert_shape first=%#x second=%#x empty=%u passes=%u flags=%#x single=%p single_passes=%u single_flags=%#x ready=%u",
                identities[0], identities[1], empty, word(result, 0), word(result, 4), single,
                single ? word(single, 0) : 0, single ? word(single, 4) : 0, single_ready);
        const char* enabled = std::getenv("QUARK_HAL3_SINGLE_DIVERT_TEST");
        if (empty && single_ready && enabled && std::strcmp(enabled, "1") == 0) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "divert_single_test selected identity=%#x table=%p", identities[0], table);
            result = single;
        }
    }
    static std::atomic<unsigned> queries{0};
    if (queries.fetch_add(1) < 128) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "divert_lookup table=%p keys=%#x,%#x count=%u ids=%#x,%#x result=%p",
                table, table ? word(table, 0) : 0, table ? word(table, 4) : 0, count,
                identities && count > 0 ? identities[0] : 0,
                identities && count > 1 ? identities[1] : 0, result);
    }
    return result;
}

extern "C" int cpp_module_set_divert_cfg_identity(uint32_t before, uint32_t after, void* table) {
    using Fn = int (*)(uint32_t, uint32_t, void*);
    static Fn real = reinterpret_cast<Fn>(original("libmmcamera2_cpp_module.so", "cpp_module_set_divert_cfg_identity"));
    if (!real) return -1;
    const int result = real(before, after, table);
    __android_log_print(ANDROID_LOG_INFO, tag,
            "divert_identity table=%p before=%#x after=%#x rc=%d keys=%#x,%#x",
            table, before, after, result, table ? word(table, 0) : 0, table ? word(table, 4) : 0);
    return result;
}

extern "C" int cpp_module_set_divert_cfg_entry(uint32_t identity, uint32_t mode,
        void* configuration, void* table) {
    using Fn = int (*)(uint32_t, uint32_t, void*, void*);
    static Fn real = reinterpret_cast<Fn>(original("libmmcamera2_cpp_module.so", "cpp_module_set_divert_cfg_entry"));
    if (!real) return -1;
    const int result = real(identity, mode, configuration, table);
    __android_log_print(ANDROID_LOG_INFO, tag,
            "divert_entry table=%p mode=%u identity=%#x rc=%d keys=%#x,%#x passes=%u flags=%#x",
            table, mode, identity, result, table ? word(table, 0) : 0, table ? word(table, 4) : 0,
            configuration ? word(configuration, 0) : 0, configuration ? word(configuration, 4) : 0);
    return result;
}

extern "C" int cpp_module_handle_buf_divert_event(void* module, void* event) {
    using Fn = int (*)(void*, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_cpp_module.so", "cpp_module_handle_buf_divert_event"));
    if (!real) return -1;
    static std::atomic<unsigned> entries{0};
    const unsigned entry_number = entries.fetch_add(1);
    const auto payload = event ? reinterpret_cast<const void*>(static_cast<uintptr_t>(word(event, 20))) : nullptr;
    const uint32_t identity = event ? word(event, 4) : 0;
    const uint32_t frame = payload ? word(payload, 0x38) : 0;
    if (module && event && payload && entry_number < 256) {
        using GetParams = int (*)(void*, uint32_t, void**, void**);
        static GetParams get_params = reinterpret_cast<GetParams>(original(
                "libmmcamera2_cpp_module.so", "cpp_module_get_params_for_identity"));
        const auto control = reinterpret_cast<void*>(static_cast<uintptr_t>(word(module, 0x20)));
        void* session = nullptr;
        void* stream = nullptr;
        const int found = get_params && control ? get_params(control, identity, &session, &stream) : -1;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "cpp_ingress sof=%u identity=%#x lookup=%d session=%p stream=%p dis_enabled=%u dis_valid=%u dis_frame=%u held=%u passthrough=%u",
                frame, identity, found, session, stream,
                session ? word(session, 0x1f88) : 0,
                session ? word(session, 0x1f8c) : 0,
                session ? word(session, 0x1f90) : 0,
                session ? word(session, 0x1f94) : 0,
                word(payload, 0x68));
    }
    const int result = real(module, event);
    if (entry_number < 256 && payload) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "cpp_ingress_return sof=%u identity=%#x rc=%d ack=%u dirty=%u",
                frame, identity, result, word(payload, 0x54), word(payload, 0x58));
    }
    return result;
}

extern "C" int iface_util_buf_divert_notify(void* iface, void* notification) {
    using Fn = int (*)(void*, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_util_buf_divert_notify"));
    if (!real) return -1;
    const void* data = nullptr;
    if (notification) std::memcpy(&data, notification, sizeof(data));
    const uint32_t frame = data ? word(data, 0x14) : 0;
    const uint32_t session = data ? word(data, 0x18) : 0;
    const uint32_t stream = data ? word(data, 0x1c) : 0;
    static std::atomic<unsigned> notifications{0};
    const bool log = notifications.fetch_add(1) < 256;
    if (log) __android_log_print(ANDROID_LOG_INFO, tag,
            "iface_divert_enter sof=%u session=%u stream=%#x", frame, session, stream);
    const int result = real(iface, notification);
    if (log) __android_log_print(ANDROID_LOG_INFO, tag,
            "iface_divert_return sof=%u session=%u stream=%#x rc=%d", frame, session, stream, result);
    return result;
}

// ARM32 ioctl arguments are forwarded unchanged. Trace only successful V4L2
// dequeues; preserve errno so the observer does not change caller behaviour.
extern "C" int ioctl(int fd, int request, ...) {
    va_list arguments;
    va_start(arguments, request);
    void* argument = va_arg(arguments, void*);
    va_end(arguments);
    using Fn = int (*)(int, int, ...);
    static Fn real = reinterpret_cast<Fn>(original("libc.so", "ioctl"));
    if (!real) { errno = ENOSYS; return -1; }
    const int result = real(fd, request, argument);
    const int saved_errno = errno;
    const uint32_t command_v201 = static_cast<uint32_t>(request);

    if (command_v201 == 0xc05056c2u && argument) {
        static std::atomic<unsigned> enqueue_words_v201{0};
        if (enqueue_words_v201.fetch_add(1) < 256) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "vfe_enqueue_words_v201 fd=%d rc=%d errno=%d "
                    "w0=%#x w1=%#x w2=%#x w3=%#x w4=%#x w5=%#x "
                    "w6=%#x w7=%#x w8=%#x w9=%#x w10=%#x w11=%#x",
                    fd, result, result < 0 ? saved_errno : 0,
                    word(argument, 0x00), word(argument, 0x04),
                    word(argument, 0x08), word(argument, 0x0c),
                    word(argument, 0x10), word(argument, 0x14),
                    word(argument, 0x18), word(argument, 0x1c),
                    word(argument, 0x20), word(argument, 0x24),
                    word(argument, 0x28), word(argument, 0x2c));
        }
    }

    if (command_v201 == 0x80805659u && result == 0 && argument &&
            word(argument, 0) == 0x08000101u) {
        static std::atomic<unsigned> event_words_v201{0};
        if (event_words_v201.fetch_add(1) < 32) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "vfe_event_words_v201 fd=%d "
                    "w0=%#x w1=%#x w2=%#x w3=%#x w4=%#x w5=%#x "
                    "w6=%#x w7=%#x w8=%#x w9=%#x w10=%#x w11=%#x "
                    "w12=%#x w13=%#x w14=%#x w15=%#x "
                    "w16=%#x w17=%#x w18=%#x w19=%#x",
                    fd,
                    word(argument, 0x00), word(argument, 0x04),
                    word(argument, 0x08), word(argument, 0x0c),
                    word(argument, 0x10), word(argument, 0x14),
                    word(argument, 0x18), word(argument, 0x1c),
                    word(argument, 0x20), word(argument, 0x24),
                    word(argument, 0x28), word(argument, 0x2c),
                    word(argument, 0x30), word(argument, 0x34),
                    word(argument, 0x38), word(argument, 0x3c),
                    word(argument, 0x40), word(argument, 0x44),
                    word(argument, 0x48), word(argument, 0x4c));
        }
    }
    static std::atomic<unsigned> stream_ioctl_trace_v189{0};
    const uint32_t command_v189 = static_cast<uint32_t>(request);
    if ((command_v189 == 0x40045612u || command_v189 == 0x40045613u) &&
            stream_ioctl_trace_v189.fetch_add(1) < 128) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "v4l2_stream_ioctl_v189 op=%s fd=%d request=%#x arg=%p rc=%d errno=%d",
                command_v189 == 0x40045612u ? "STREAMON" : "STREAMOFF",
                fd, command_v189, argument, result, saved_errno);
    }
    static std::atomic<unsigned> vfe_dq_attempts_v182{0};
    const uint32_t request_u32_v182 = static_cast<uint32_t>(request);
    if (request_u32_v182 == 0x80805659u) {
        const uint32_t type_v182 =
                result == 0 && argument ? word(argument, 0) : 0xffffffffu;
        const bool isp_event_v182 = result == 0 && argument &&
                type_v182 >= 0x08000000u && type_v182 < 0x08001000u;
        if (result != 0 || isp_event_v182) {
            const unsigned seq_v182 = vfe_dq_attempts_v182.fetch_add(1);
            if (seq_v182 < 256) {
                const uint32_t event_sequence_v182 =
                        isp_event_v182 ? word(argument, 0x4c) : 0;
                const uint32_t pending_v182 =
                        isp_event_v182 ? word(argument, 0x48) : 0;
                const uint32_t sof_v182 =
                        isp_event_v182 ? word(argument, 0x1c) : 0;
                const uint32_t session_v182 =
                        isp_event_v182 ? word(argument, 0x20) : 0;
                const uint32_t stream_v182 =
                        isp_event_v182 ? word(argument, 0x24) : 0;
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "vfe_dq_attempt_v182 seq=%u fd=%d rc=%d errno=%d type=%#x "
                        "sequence=%u pending=%u sof=%u session=%u stream=%#x",
                        seq_v182, fd, result, result == 0 ? 0 : saved_errno,
                        type_v182, event_sequence_v182, pending_v182, sof_v182,
                        session_v182, stream_v182);
            }
        }
    }

    // Trace camera NEW_SESSION events and their kernel ACK without changing arguments.
    static std::atomic<unsigned> camera_evt_ack_trace_v183{0};
    const uint32_t ioctl_low_v183 = static_cast<uint32_t>(request) & 0xffffu;
    if (argument && (ioctl_low_v183 == 0x565au || ioctl_low_v183 == 0x56e0u)) {
        const unsigned seq_v183 = camera_evt_ack_trace_v183.fetch_add(1);
        if (seq_v183 < 256) {
            if (ioctl_low_v183 == 0x565au) {
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "camera_evt_sub_v183 seq=%u fd=%d rc=%d errno=%d type=%#x id=%u flags=%#x",
                        seq_v183, fd, result, result == 0 ? 0 : saved_errno,
                        word(argument, 0), word(argument, 4), word(argument, 8));
            } else {
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "camera_evt_ack_v183 seq=%u fd=%d rc=%d errno=%d command=%#x status=%#x "
                        "session=%u stream=%u event_type=%#x event_id=%u arg=%#x",
                        seq_v183, fd, result, result == 0 ? 0 : saved_errno,
                        word(argument, 0), word(argument, 4), word(argument, 8),
                        word(argument, 12), word(argument, 36), word(argument, 40),
                        word(argument, 28));
            }
        }
    }
    if (static_cast<uint32_t>(request) == 0x80805659u &&
            result == 0 && argument && word(argument, 0) == 0x08002000u) {
        static std::atomic<unsigned> camera_new_session_dq_v183{0};
        const unsigned seq_v183 = camera_new_session_dq_v183.fetch_add(1);
        if (seq_v183 < 128) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "camera_new_session_dq_v183 seq=%u fd=%d type=%#x id=%u command=%#x "
                    "status=%#x session=%u stream=%u arg=%#x pending=%u sequence=%u",
                    seq_v183, fd, word(argument, 0), word(argument, 4),
                    word(argument, 8), word(argument, 12), word(argument, 16),
                    word(argument, 20), word(argument, 36),
                    word(argument, 72), word(argument, 76));
        }
    }

    errno = saved_errno;
    return result;
}

// Opt-in isolation of automatic chroma downsampling in the diagnostic daemon.
// Installed ARM32 iface_util_decide_cds_update uses four core-register slots;
// return 0 is its normal successful no-update path. No session fields are changed.
extern "C" int iface_util_decide_cds_update(uintptr_t iface, uintptr_t id,
        uintptr_t argument2, uintptr_t stats) {
    const char* enabled = std::getenv("QUARK_HAL3_DISABLE_CDS_TEST");
    if (enabled && std::strcmp(enabled, "1") == 0) {
        static std::atomic<unsigned> calls{0};
        if (calls.fetch_add(1) < 64) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "cds_isolation no_update id=%#x", static_cast<unsigned>(id));
        }
        return 0;
    }
    using Fn = int (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    static Fn next = reinterpret_cast<Fn>(
            dlsym(RTLD_NEXT, "iface_util_decide_cds_update"));
    static std::atomic<unsigned> chain_calls_v191{0};
    const unsigned seq_v191 = chain_calls_v191.fetch_add(1);
    if (!next) {
        if (seq_v191 < 8) {
            __android_log_print(ANDROID_LOG_ERROR, tag,
                    "cds_trace_chain_v191 next_missing id=%#x",
                    static_cast<unsigned>(id));
        }
        return -1;
    }
    if (seq_v191 < 32) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "cds_trace_chain_v191 enter seq=%u id=%#x",
                seq_v191, static_cast<unsigned>(id));
    }
    const int rc_v191 = next(iface, id, argument2, stats);
    if (seq_v191 < 32) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "cds_trace_chain_v191 return seq=%u rc=%d", seq_v191, rc_v191);
    }
    return rc_v191;
}

namespace {
using SensorProcess = int (*)(void*, unsigned, void*);
std::atomic<SensorProcess> original_sensor_process{nullptr};
int traced_sensor_process(void* control, unsigned event, void* data) {
    const auto real = original_sensor_process.load();
    if (!real) return -1;
    static std::atomic<unsigned> calls{0};
    const bool trace_call = calls.fetch_add(1) < 128;
    if (trace_call) {
        __android_log_print(ANDROID_LOG_INFO, tag, "sensor_selection input event=%u", event);
        if (data && (event == 28 || event == 58 || event == 59))
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_selection scalar event=%u value=%u", event, word(data, 0));
        // Installed SENSOR_GET_OUTPUT_DIMENSION handler reads these three words.
        if (data && event == 20)
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_selection dimensions input=%u,%u,%u",
                    word(data, 0), word(data, 4), word(data, 8));
    }
    // Isolated comparison: installed SENSOR_SET_RESOLUTION (event 32) checks
    // private sensor HAL version only to choose its legacy or HAL3 selector.
    // Restore the value immediately after this synchronous call.
    void* selector_state = nullptr;
    uint32_t saved_hal_version = 0;
    bool legacy_selector_test = false;
    const char* selector_test = std::getenv("QUARK_HAL3_LEGACY_SENSOR_SELECTOR_TEST");
    const char* still_selector = std::getenv("QUARK_HAL3_NATIVE_STILL_SELECTOR_TEST");
    void* selector_intent_state = nullptr;
    if (event == 32 && control) {
        std::memcpy(&selector_intent_state,
                static_cast<unsigned char*>(control) + 4, sizeof(selector_intent_state));
    }
    const uint32_t capture_intent = selector_intent_state ?
            word(selector_intent_state, 0x130) : 0xffffffffu;
    const bool native_still = event == 32 && data && still_selector &&
            std::strcmp(still_selector, "1") == 0 &&
            (capture_intent == 2u || capture_intent == 4u);
    if (native_still) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_selector v149: preserving HAL3 intent=%u width=%u height=%u mask=%#x",
                capture_intent, word(data, 0), word(data, 4), word(data, 8));
    }
    if (event == 32 && control && data && selector_test && !native_still &&
            std::strcmp(selector_test, "1") == 0) {
        std::memcpy(&selector_state, static_cast<unsigned char*>(control) + 4,
                sizeof(selector_state));
        if (selector_state) {
            saved_hal_version = word(selector_state, 0x12c);
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "sensor_selector probe event=%u hal=%u mode=%u intent=%u",
                        event, saved_hal_version, word(selector_state, 0x44),
                        word(selector_state, 0x130));
            if (saved_hal_version == 3) {
                const uint32_t legacy = 1;
                std::memcpy(static_cast<unsigned char*>(selector_state) + 0x12c,
                        &legacy, sizeof(legacy));
                legacy_selector_test = true;
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "sensor_selector isolation v149: preview resolution request");
            }
        }
    }
    const int rc = real(control, event, data);
    if (legacy_selector_test) {
        std::memcpy(static_cast<unsigned char*>(selector_state) + 0x12c,
                &saved_hal_version, sizeof(saved_hal_version));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_selector restored: hal=%u mode=%u rc=%d", saved_hal_version,
                word(selector_state, 0x44), rc);
    }
    if (trace_call && control) {
        void* state = nullptr;
        std::memcpy(&state, static_cast<unsigned char*>(control) + 4, sizeof(state));
        if (state)
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_selection result event=%u rc=%d mode=%u hal=%u intent=%u",
                    event, rc, word(state, 0x44), word(state, 0x12c), word(state, 0x130));
    }
    // Installed ARM32 dispatcher: event 7 writes resolution at data+4/+8;
    // control+4 points to sensor state, whose current mode is at +0x44.
    if (rc == 0 && control && data && event == 7) {
        void* state = nullptr;
        std::memcpy(&state, static_cast<unsigned char*>(control) + 4, sizeof(state));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_mode event=%u mode=%u width=%u height=%u",
                event, state ? word(state, 0x44) : 0xffffffffu,
                word(data, 4), word(data, 8));
    }
    if (rc == 0 && data && event == 6) {
        float fps = 0;
        std::memcpy(&fps, data, sizeof(fps));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_current_fps value=%.6f", static_cast<double>(fps));
    }
    return rc;
}
}
extern "C" int sensor_sub_module_init(void* table) {
    using Fn = int (*)(void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_sensor_modules.so", "sensor_sub_module_init"));
    if (!real) return -1;
    const int rc = real(table);
    const char* enabled = std::getenv("QUARK_HAL3_SENSOR_MODE_TRACE");
    if (rc == 0 && table && enabled && std::strcmp(enabled, "1") == 0) {
        SensorProcess process = nullptr;
        std::memcpy(&process, static_cast<unsigned char*>(table) + 4, sizeof(process));
        Dl_info info{};
        // Only wrap the exact dispatcher reviewed in the installed Quark blob.
        if (process && dladdr(reinterpret_cast<void*>(process), &info) && info.dli_fbase &&
                reinterpret_cast<uintptr_t>(process) -
                reinterpret_cast<uintptr_t>(info.dli_fbase) == 0xf4adu) {
            original_sensor_process.store(process);
            SensorProcess traced = traced_sensor_process;
            std::memcpy(static_cast<unsigned char*>(table) + 4, &traced, sizeof(traced));
            __android_log_print(ANDROID_LOG_INFO, tag, "sensor_mode observer installed");
        } else {
            __android_log_print(ANDROID_LOG_WARN, tag, "sensor_mode observer skipped: dispatcher mismatch");
        }
    }
    return rc;
}

namespace {
thread_local void* allocating_native_stream = nullptr;
}
extern "C" int iface_util_request_image_buf_native(void* iface, void* session, void* stream) {
    using Fn = int (*)(void*, void*, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_util_request_image_buf_native"));
    if (!real) return -1;
    void* previous = allocating_native_stream;
    allocating_native_stream = stream;
    const int rc = real(iface, session, stream);
    allocating_native_stream = previous;
    return rc;
}
extern "C" int iface_request_buf(void* manager, void* request) {
    using Fn = int (*)(void*, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_request_buf"));
    if (!real) return -1;
    const char* enabled = std::getenv("QUARK_HAL3_NATIVE_POOL_TEST");
    // Installed ARM32 native request: total/current counts at 0x10/0x14,
    // native flag at 0x124. The caller's stream records both counts as bytes.
    // Change both records together so allocation and teardown agree.
    if (enabled && std::strcmp(enabled, "1") == 0 && request && allocating_native_stream &&
            word(request, 0x124) == 1 && word(request, 0x10) == 5 && word(request, 0x14) == 5) {
        auto* stream = static_cast<unsigned char*>(allocating_native_stream);
        if (stream[0x224] == 5 && stream[0x225] == 5) {
            const uint32_t count = 7;
            std::memcpy(static_cast<unsigned char*>(request) + 0x10, &count, sizeof(count));
            std::memcpy(static_cast<unsigned char*>(request) + 0x14, &count, sizeof(count));
            stream[0x224] = stream[0x225] = 7;
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "native_pool isolation session=%u stream=%#x buffers=7",
                    word(request, 8), word(request, 4));
        }
    }
    return real(manager, request);
}
