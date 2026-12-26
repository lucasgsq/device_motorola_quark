// Consolidation stage: functional HAL3 daemon adapters, still isolated and opt-in.
// Tested ARM32 vendor layouts only. Temporary launcher bootstrap is retained.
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
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "af_state_tracker_v35.h"
#include "SensorBridgeV37.h"
#include "AfLifetimeV64.h"
#include "PipeReadyV66.h"
#include "FrontVideoVfe.h"
#include "CppFhdClock.h"
#include "../hal3-integration/PhotoCdsScope.h"
#include "NativeLockForwardV76.h"
#include "NativeLockRawV71.h"
#include "NativeLockFieldsV72.h"
#include "SensorRegistersAudit.h"
#include "FullHd60Sensor.h"
namespace {bool af_lifetime_enabled_v64();void af_lifetime_trace_v64(const char* event);}

namespace {
constexpr const char* tag = "QuarkHal3DaemonAdapter";
std::atomic<int> observed_request_focus_mode{-1};
QuarkAfStateTrackerV35 af_tracker_v35;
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


namespace {
void report_cpp_fhd_clock(bool enabled, int result) {
    __android_log_print(result == 0 ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, tag,
            "quark_cpp_fhd_clock nominal=%d rc=%d", enabled, result);
}
}

// Temporary VFE dequeue diagnostic.
extern "C" int ioctl(int fd, int request, ...) {
    va_list arguments;
    va_start(arguments, request);
    void* argument = va_arg(arguments, void*);
    va_end(arguments);

    using Fn = int (*)(int, int, ...);
    static Fn real = reinterpret_cast<Fn>(original("libc.so", "ioctl"));
    if (!real) {
        errno = ENOSYS;
        return -1;
    }

    const int result = quark_cpp_fhd::handles(static_cast<uint32_t>(request))
            ? quark_cpp_fhd::ioctl(real, fd, request, argument, report_cpp_fhd_clock)
            : (static_cast<unsigned>(request) == quark_fhd60::kSensorIoctl ?
                    quark_fhd60::sensorIoctl(real, fd, request, argument) :
                    quark_front_vfe::ioctl(real, fd, request, argument));
    const int saved_errno = errno;
    quark_sensor_audit::observe(fd, request, argument, result);
    static std::atomic<unsigned> enqueue_trace_v186{0};
    if (static_cast<uint32_t>(request) == 0xc05056c2u && argument &&
            enqueue_trace_v186.fetch_add(1) < 512) {
        int32_t buf_idx = -1;
        std::memcpy(&buf_idx,
                static_cast<const unsigned char*>(argument) + 4,
                sizeof(buf_idx));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "vfe_enqueue_v186 fd=%d rc=%d errno=%d handle=%#x buf_idx=%d",
                fd, result, result < 0 ? saved_errno : 0,
                word(argument, 0), buf_idx);
        __android_log_print(ANDROID_LOG_INFO, tag,
                "vfe_enqueue_words_v200 "
                "w0=%#x w1=%#x w2=%#x w3=%#x w4=%#x w5=%#x "
                "w6=%#x w7=%#x w8=%#x w9=%#x w10=%#x w11=%#x",
                word(argument, 0x00), word(argument, 0x04),
                word(argument, 0x08), word(argument, 0x0c),
                word(argument, 0x10), word(argument, 0x14),
                word(argument, 0x18), word(argument, 0x1c),
                word(argument, 0x20), word(argument, 0x24),
                word(argument, 0x28), word(argument, 0x2c));
    }
    static std::atomic<int> vfe_fd{-1};
    static std::atomic<unsigned> ioctl_audit{0};
    const bool is_dqevent =
            static_cast<uint32_t>(request) == 0x80805659u;
    if (is_dqevent && result == 0 && argument &&
            word(argument, 0) == 0x8000100u) {
        vfe_fd.store(fd, std::memory_order_relaxed);
    }
    if (!is_dqevent && fd == vfe_fd.load(std::memory_order_relaxed) &&
            ioctl_audit.fetch_add(1) < 256) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "vfe_ioctl_audit_v185 fd=%d request=%#x rc=%d errno=%d",
                fd, static_cast<unsigned>(request), result,
                result < 0 ? saved_errno : 0);
    }
    static std::atomic<unsigned> traced{0};
    if (static_cast<uint32_t>(request) == 0x80805659u &&
            traced.fetch_add(1) < 128) {
        const bool have_event = result == 0 && argument;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "vfe_dq_adapter_v184 fd=%d rc=%d errno=%d type=%#x sequence=%u pending=%u sof=%u session=%u stream=%#x",
                fd, result, saved_errno,
                have_event ? word(argument, 0) : 0,
                have_event ? word(argument, 0x4c) : 0,
                have_event ? word(argument, 0x48) : 0,
                have_event ? word(argument, 0x1c) : 0,
                have_event ? word(argument, 0x20) : 0,
                have_event ? word(argument, 0x24) : 0);
        if (have_event && word(argument, 0) == 0x8000101u) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "vfe_event_words_v200 "
                    "w0=%#x w1=%#x w2=%#x w3=%#x w4=%#x w5=%#x "
                    "w6=%#x w7=%#x w8=%#x w9=%#x w10=%#x w11=%#x "
                    "w12=%#x w13=%#x w14=%#x w15=%#x "
                    "w16=%#x w17=%#x w18=%#x w19=%#x",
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
    errno = saved_errno;
    return result;
}

// Bounded test trace saved beside the already isolated request map.
namespace {
void still_queue_trace(const char* format, ...) {
    char message[768];
    va_list arguments;
    va_start(arguments, format);
    const int length = std::vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(message)) return;
    __android_log_write(ANDROID_LOG_INFO, tag, message);
    const char* map_path = std::getenv("QUARK_HAL3_REQUEST_MAP_PATH");
    constexpr const char* prefix = "/data/cam/quark-hal3-request-map-";
    if (!map_path || std::strncmp(map_path, prefix, std::strlen(prefix)) != 0 ||
            std::strstr(map_path, "..")) return;
    char path[512];
    const int path_length = std::snprintf(path, sizeof(path), "%s.trace", map_path);
    if (path_length <= 0 || static_cast<size_t>(path_length) >= sizeof(path)) return;
    const int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return;
    const ssize_t written = write(fd, message, static_cast<size_t>(length));
    if (written != length) __android_log_write(ANDROID_LOG_ERROR, tag, "still queue trace write failed");
    close(fd);
}
}

// Observe the installed 16-byte bus header: session/type/size/payload.
// liboemcamera's bus callback copies these exact four ARM32 words.
extern "C" int mct_module_post_bus_msg(void* module, void* message) {
    using Fn = int (*)(void*, void*);
    static Fn real = reinterpret_cast<Fn>(original("liboemcamera.so", "mct_module_post_bus_msg"));
    if (!real || real == &mct_module_post_bus_msg) std::abort();
    const char* enabled = std::getenv("QUARK_HAL3_TRACE_STATS_BUS_TEST");
    const char* passive = std::getenv("QUARK_HAL3_PASSIVE_AF_STATE_BRIDGE_TEST");
    const char* automatic = std::getenv("QUARK_HAL3_AF_AUTO_STATE_BRIDGE_TEST");
    const bool bridge_enabled = (passive && std::strcmp(passive, "1") == 0) ||
            (automatic && std::strcmp(automatic, "1") == 0);
    const bool trace_enabled = enabled && std::strcmp(enabled, "1") == 0;
    const bool sensor_bridge = quark_sensor_bridge_v37_enabled();
    const bool observe = trace_enabled || bridge_enabled || sensor_bridge;
    static std::atomic<unsigned> by_type[80]{};
    bool trace = false;
    uint32_t header[4]{};
    unsigned ordinal = 0, count = 0;
    unsigned char bytes[96]{};
    if (observe && message) {
        std::memcpy(header, message, sizeof(header));
        if (trace_enabled && header[1] < 80) {
            ordinal = by_type[header[1]].fetch_add(1);
            trace = ordinal < 256;
        }
        // Keep functional focus independent of the diagnostic message budget.
        unsigned limit = trace ? 8u : 0u;
        if (header[1] == 4 && header[2] == 44 && (trace || bridge_enabled)) limit = 44;
        // Installed type 16 copies 72 bytes; type 12 copies its declared size
        // (observed exactly 92). These remain read-only diagnostic observations.
        if ((trace || sensor_bridge) && header[1] == 16 && header[2] == 72) limit = 72;
        if (trace && header[1] == 3 && header[2] == 52) limit = 52;
        if (trace && header[1] == 12 && header[2] == 92) limit = 92;
        if (limit && header[3] && header[2] > 0 && header[2] <= 65536u) {
            count = header[2] < limit ? header[2] : limit;
            std::memcpy(bytes, reinterpret_cast<const void*>(static_cast<uintptr_t>(header[3])), count);
        }
    }
    const int result = real(module, message);
    if (sensor_bridge && observe && message && result)
        quark_sensor_bridge_v37(real, module, header, bytes, count, trace, still_queue_trace);
    if (observe && message && header[1] == 44) af_tracker_v35.native(header[0]);
    if (bridge_enabled && result && quark_af_result_tick_v51(header[1],header[2])) {
        if (header[1] == 4 && header[2] == 44 && count == 44) {
            uint32_t legacy = 0;
            std::memcpy(&legacy, bytes, sizeof(legacy));
            af_tracker_v35.legacy(header[0], legacy);
        }
        const auto state = af_tracker_v35.snapshot(header[0]);
        const bool selected = state.valid && (((state.mode == 3 || state.mode == 5 || state.mode == 6) && passive && std::strcmp(passive, "1") == 0) ||
                (state.mode == 0 && automatic && std::strcmp(automatic, "1") == 0));
        if (selected) {
            uint32_t mode = static_cast<uint32_t>(state.mode);
            uint32_t mode_message[4] = {header[0], 64u, 4u, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&mode))};
            const int mode_rc = real(module, mode_message);
            uint8_t value = static_cast<uint8_t>(state.state);
            uint32_t state_message[4] = {header[0], 44u, 1u, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&value))};
            const int state_rc = real(module, state_message);
            if (trace) still_queue_trace("af_bridge_v35 session=%u mode=%d state=%d trigger_id=%u mode_rc=%d state_rc=%d tick=%u\n",
                    header[0], state.mode, state.state, state.trigger_id, mode_rc, state_rc,header[1]);
        }
    }
    if (trace) {
        char hex[193]{};
        for (unsigned i = 0; i < count; ++i) std::snprintf(hex + i * 2, 3, "%02x", bytes[i]);
        still_queue_trace("stats_bus_v30 session=%u type=%u ordinal=%u declared_bytes=%u copied=%u payload=%s rc=%d\n",
                header[0], header[1], ordinal, header[2], count, hex, result);
    }
    return result;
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
QuarkPipeReadyV66 pipe_ready_v66;
bool multi_pipe_ready_v66() {
    const char* enabled=std::getenv("QUARK_HAL3_MULTI_PIPE_READY_TEST");
    return enabled && std::strcmp(enabled,"1")==0;
}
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
    if(multi_pipe_ready_v66())pipe_ready_v66.observe(identity,sof);
}
bool session_reset_enabled_v49() {
    const char* enabled=std::getenv("QUARK_HAL3_SESSION_RESET_TEST");
    return enabled && std::strcmp(enabled,"1")==0;
}
int truncate_owned_request_map_v49() {
    const char* path=std::getenv("QUARK_HAL3_REQUEST_MAP_PATH");
    constexpr const char* prefix="/data/cam/quark-hal3-request-map-";
    if(!path || std::strncmp(path,prefix,std::strlen(prefix))!=0 || std::strstr(path,".."))return -EINVAL;
    const int fd=open(path,O_WRONLY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return errno==ENOENT?0:-errno;
    struct stat info{};int result=-EPERM;
    if(fstat(fd,&info)==0 && S_ISREG(info.st_mode) && info.st_uid==geteuid() && info.st_nlink==1)
        result=ftruncate(fd,0)==0?1:-errno;
    close(fd);return result;
}
void reset_camera_session_v49(uint32_t session) {
    if(!session_reset_enabled_v49())return;
    bool relevant=false,foreign=false;
    {
        std::lock_guard<std::mutex> lock(requested_frames_mutex);
        for(auto& entry:requested_frames) {
            if(entry.present && entry.session==session) {entry=RequestedFrame{};relevant=true;}
            else if(entry.present)foreign=true;
        }
        if(have_assigned_sof && last_assigned_session==session) {
            have_assigned_sof=false;last_assigned_session=0;last_assigned_sof=0;relevant=true;
        }
        if(have_observed_sof && observed_session==session) {
            have_observed_sof=false;observed_session=0;observed_sof=0;relevant=true;
        }
    }
    {std::lock_guard<std::mutex> lock(requested_frames_mutex);relevant=pipe_ready_v66.reset(session)||relevant;}
    // The isolated module permits one active camera. Never truncate a map that
    // still contains another session's queued entries.
    const int truncated=relevant && !foreign?truncate_owned_request_map_v49():0;
    const bool focus=af_tracker_v35.reset(session);
    if(focus)observed_request_focus_mode.store(-1);
    const bool sensor=quark_sensor_reset_v49(session);
    still_queue_trace("session_reset_v49 session=%u queue_reset=%d af_reset=%d sensor_reset=%d map_truncated=%d foreign=%d\n",
        session,relevant,focus,sensor,truncated,foreign);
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
    const char* lock_mode=std::getenv("QUARK_HAL3_NATIVE_LOCK_SEQUENCE_TEST");
    const bool lock_diag=lock_mode && (std::strcmp(lock_mode,"1")==0 || std::strcmp(lock_mode,"2")==0);
    QuarkNativeLockForwardV76 lock_forward;
    const void* selection = nullptr;
    bool have_frame = false;
    for (uint32_t i = 0; i < count; ++i) {
        const auto entry = entries + i * 8;
        const auto data = reinterpret_cast<const void*>(static_cast<uintptr_t>(word(entry, 4)));
        if (!data) continue;
        const char* trace_3a = std::getenv("QUARK_HAL3_TRACE_3A_TEST");
        const uint32_t parameter = word(entry, 0);
        if(lock_diag)lock_forward.observe(parameter,data);
        if (parameter == 4) {
            uint8_t mode = 0;
            std::memcpy(&mode, data, sizeof(mode));
            observed_request_focus_mode.store(mode);
            af_tracker_v35.mode(word(event, 4) >> 16, mode);
        }
        if (parameter == 100) {
            uint8_t trigger = 0;
            std::memcpy(&trigger, data, sizeof(trigger));
            const uint32_t id = word(data, 4);
            af_tracker_v35.trigger(word(event, 4) >> 16, trigger, id);
            still_queue_trace("af_trigger_received_v35 session=%u trigger=%u id=%u\n",
                    word(event, 4) >> 16, trigger, id);
        }
        if (trace_3a && std::strcmp(trace_3a, "1") == 0 && parameter >= 1 && parameter <= 13) {
            uint8_t first = 0;
            std::memcpy(&first, data, sizeof(first));
            still_queue_trace("camera_3a_received tag=%u first_byte=%u\n", parameter, first);
        }
        switch (word(entry, 0)) {
            case 0: version = word(data, 0); break;
            case 93: android_frame = word(data, 0); have_frame = true; break;
            case 145: selection = data; break;
        }
    }
    if(lock_diag && version==3 && have_frame)
        still_queue_trace("native_lock_forward_v76 session=%u frame=%u ae=%d awb=%d observed_command=1\n",
            word(event,4)>>16,android_frame,lock_forward.ae,lock_forward.awb);
    const char* still_trace = std::getenv("QUARK_HAL3_STILL_QUEUE_TRACE");
    if (still_trace && std::strcmp(still_trace, "1") == 0) {
        static std::atomic<unsigned> batches{0};
        if (batches.fetch_add(1) < 16) {
            still_queue_trace("still_queue batch count=%u version=%u have_frame=%u frame=%u selection=%u identity=%#x sof=%u\n",
                    count, version, have_frame, android_frame, selection != nullptr,
                    word(event, 4), word(event, 16));
            for (uint32_t i = 0; i < count; ++i)
                still_queue_trace("still_queue tag=%u\n", word(entries + i * 8, 0));
            std::fflush(stderr);
        }
    }
    // v222: Android frame numbering restarts at zero when the camera is
    // reopened, while this preloaded adapter remains alive. Reset the request
    // epoch so a previous session's high SOF cannot force the new requests
    // into an unreachable future sensor frame.
    if (version == 3 && have_frame && android_frame == 0) {
        const uint32_t reset_session_v222 = word(event, 4) >> 16;
        {
            std::lock_guard<std::mutex> lock(requested_frames_mutex);
            for (auto& entry_v222 : requested_frames)
                entry_v222 = RequestedFrame{};

            have_assigned_sof = false;
            last_assigned_session = 0;
            last_assigned_sof = 0;

            have_observed_sof = false;
            observed_session = 0;
            observed_sof = 0;

            pipe_ready_v66.reset(reset_session_v222);
        }

        const int truncated_v222 = truncate_owned_request_map_v49();
        __android_log_print(ANDROID_LOG_INFO, tag,
                "request_epoch_reset_v222 session=%u android=0 "
                "assigned=0 observed=0 map=%d",
                reset_session_v222, truncated_v222);
    }

    if (version != 3 || !have_frame || !selection) return;
    const uint32_t stream_count = word(selection, 0);
    if (still_trace && std::strcmp(still_trace, "1") == 0) {
        still_queue_trace("still_queue selection count=%u words=%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
                stream_count, word(selection, 0), word(selection, 4), word(selection, 8),
                word(selection, 12), word(selection, 16), word(selection, 20),
                word(selection, 24), word(selection, 28), word(selection, 32));
    }
    if (!stream_count || stream_count > 8) return;
    unsigned delay = 0;
    if (const char* value = std::getenv("QUARK_HAL3_REQUEST_QUEUE_DELAY")) {
        const int parsed = std::atoi(value);
        if (parsed >= 0 && parsed <= 4) delay = static_cast<unsigned>(parsed);
    }
    const char* startup_flag = std::getenv("QUARK_HAL3_QUEUE_STARTUP_WAIT_TEST");
    const bool startup_wait = startup_flag && std::strcmp(startup_flag, "1") == 0;
    if (startup_wait) {
        const uint32_t requested_session = word(event, 4) >> 16;
        bool ready = false;
        unsigned waits = 0;
        for (; waits < 50; ++waits) {
            {
                std::lock_guard<std::mutex> lock(requested_frames_mutex);
                ready = have_observed_sof && observed_session == requested_session;
            }
            if (ready) break;
            usleep(5000);
        }
        still_queue_trace("queue_startup observed_ready=%u wait_steps=%u\n", ready, waits);
    }
    // The facade normalizes native requests to processed, processed, JPEG.
    // Wait only at the first request of this stream epoch; JPEG may bypass CPP.
    if(multi_pipe_ready_v66() && stream_count==3) {
        const uint32_t session=word(event,4)>>16,first=word(selection,4),second=word(selection,8);
        bool startup=false;
        {std::lock_guard<std::mutex> lock(requested_frames_mutex);startup=!have_assigned_sof || last_assigned_session!=session;}
        if(startup) {
            unsigned waits=0,one=0,two=0;bool ready=false;
            for(;waits<50;++waits) {
                {std::lock_guard<std::mutex> lock(requested_frames_mutex);
                    ready=pipe_ready_v66.ready(session,first,second);one=pipe_ready_v66.samples(session,first);two=pipe_ready_v66.samples(session,second);}
                if(ready)break;usleep(5000);
            }
            // Preserve native forwarding on timeout; the matrix treats it as
            // a failed readiness test rather than silently claiming success.
            still_queue_trace("multi_pipe_v66 session=%u first=%u second=%u samples=%u,%u ready=%d waits=%u\n",
                session,first,second,one,two,ready,waits);
        }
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
        const char* future_sof = std::getenv("QUARK_HAL3_QUEUE_FUTURE_SOF_TEST");
        if (future_sof && std::strcmp(future_sof, "1") == 0 && have_observed_sof &&
                observed_session == entry.session && static_cast<int32_t>(entry.sof - observed_sof) <= 0) {
            const uint32_t previous_sof = entry.sof;
            entry.sof = observed_sof + delay + 1;
            still_queue_trace("queue_future corrected android=%u old_sof=%u observed=%u assigned=%u\n",
                    entry.android_frame, previous_sof, observed_sof, entry.sof);
        }
        if (startup_wait && have_observed_sof && observed_session == entry.session) {
            const uint32_t earliest = observed_sof + delay + 1;
            if (static_cast<int32_t>(entry.sof - earliest) < 0) entry.sof = earliest;
        }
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
        if (still_trace && std::strcmp(still_trace, "1") == 0)
            still_queue_trace("still_queue assigned session=%u sof=%u android=%u streams=%u observed=%u comparable=%u\n",
                    entry.session, entry.sof, entry.android_frame, entry.count,
                    observed_sof, have_observed_sof && observed_session == entry.session);
        __android_log_print(ANDROID_LOG_INFO, tag,
                "queue_timing android=%u assigned=%u observed=%u comparable=%u stale=%u",
                entry.android_frame, entry.sof, observed_sof,
                have_observed_sof && observed_session == entry.session,
                have_observed_sof && observed_session == entry.session &&
                    static_cast<int32_t>(entry.sof - observed_sof) <= 0);
    }
    const char* map_path = std::getenv("QUARK_HAL3_REQUEST_MAP_PATH");
    constexpr const char* map_prefix = "/data/cam/quark-hal3-request-map-";
    if (map_path && std::strncmp(map_path, map_prefix, std::strlen(map_prefix)) == 0) {
        // Retry failed opens and attach to the shared map if the HAL created it first.
        static std::mutex map_mutex;
        static int map_fd = -1;
        static bool hd60_epoch = false;
        static bool map_permissions_ready = false;
        std::lock_guard<std::mutex> map_guard(map_mutex);
        if (entry.android_frame == 0) {
            hd60_epoch = quark_front_scope::held(QUARK_HD60_SCOPE);
            map_permissions_ready = false;
            if (hd60_epoch)
                __android_log_print(ANDROID_LOG_INFO, tag, "quark_hd60_request_map fast_permissions=1");
            if (map_fd >= 0) {
                close(map_fd);
                map_fd = -1;
            }
            map_fd = open(map_path,
                    O_WRONLY | O_CREAT | O_TRUNC | O_APPEND |
                            O_CLOEXEC | O_NOFOLLOW,
                    0640);
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "request_map_epoch_v207 session=%u first_sof=%u reset=%d",
                    entry.session, entry.sof, map_fd >= 0);
        } else if (map_fd < 0) {
            map_fd = open(map_path,
                    O_WRONLY | O_CREAT | O_APPEND |
                            O_CLOEXEC | O_NOFOLLOW,
                    0640);
        }
        // Configure the descriptor before the first record and retry on
        // failure. Reapplying the same mode on each HD60 request needlessly
        // serializes file metadata updates in front of the native enqueue.
        if (map_fd >= 0 && (!hd60_epoch || !map_permissions_ready)) {
            map_permissions_ready = fchmod(map_fd, 0640) == 0;
            if (!map_permissions_ready)
                __android_log_print(ANDROID_LOG_ERROR, tag, "queue map chmod failed: %s", std::strerror(errno));
        }
        if (map_fd >= 0) {
            const uint32_t record[] = {0x51484d31u, entry.session, entry.sof, entry.android_frame};
            if (write(map_fd, record, sizeof(record)) != static_cast<ssize_t>(sizeof(record))) {
                __android_log_print(ANDROID_LOG_ERROR, tag, "queue map write failed: %s", std::strerror(errno));
            }
        } else {
            __android_log_print(ANDROID_LOG_ERROR, tag, "queue map open failed path=%s errno=%d: %s",
                    map_path, errno, std::strerror(errno));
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

// Installed ARM32 liboemcamera: controller destroy consumes uint32 session
// and returns 0/1. Its successful path joins controller/bus workers and destroys
// the pipeline before returning. The private daemon imports it through the PLT.
extern "C" int mct_controller_destroy(uint32_t session) {
    using Fn=int (*)(uint32_t);
    static Fn real=reinterpret_cast<Fn>(original("liboemcamera.so","mct_controller_destroy"));
    if(!real || real==&mct_controller_destroy)return 0;
    const int result=real(session);
    if(af_lifetime_enabled_v64())af_lifetime_trace_v64("controller_destroy");
    if(result && session_reset_enabled_v49()) {
        Dl_info owner{};
        const uintptr_t address=reinterpret_cast<uintptr_t>(real);
        if(dladdr(reinterpret_cast<void*>(real),&owner) && owner.dli_fbase &&
            ((address-reinterpret_cast<uintptr_t>(owner.dli_fbase))&~uintptr_t(1))==0x984cu)
            reset_camera_session_v49(session);
        else still_queue_trace("session_reset_v49 abi_guard=unsupported session=%u\n",session);
    }
    return result;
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
    const char* still_trace = std::getenv("QUARK_HAL3_STILL_QUEUE_TRACE");
    if (still_trace && std::strcmp(still_trace, "1") == 0) {
        static std::atomic<unsigned> lookups{0};
        if (lookups.fetch_add(1) < 48)
            still_queue_trace("still_image cpp identity=%#x sof=%u stream=%u arg4=%u type=%u vendor=%d selected=%u result=%d\n",
                    identity, arg2, arg3, arg4, stream_type, vendor_result, selected, result);
    }
    return result;
}



// Used only by the explicit temporary launcher. No bootstrap on normal loading.
__attribute__((constructor)) static void quark_adapter_test_bootstrap() {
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
    unsetenv("QUARK_DAEMON_TRACE_BOOTSTRAP");
    __android_log_print(ANDROID_LOG_INFO, tag,
            "bootstrap ready: uid=%u gid=%u CAP_SYS_NICE context=mm-qcamerad",
            static_cast<unsigned>(getuid()), static_cast<unsigned>(getgid()));
}

extern "C" int iface_set_super_param(void* iface, void* port,
        uint32_t session, uint32_t stream, void* event) {
    using Fn = int (*)(void*, void*, uint32_t, uint32_t, void*);
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_set_super_param"));
    if (!real) return -1;
    const char* still_trace = std::getenv("QUARK_HAL3_STILL_QUEUE_TRACE");
    if (still_trace && std::strcmp(still_trace, "1") == 0) {
        static std::atomic<unsigned> calls{0};
        if (calls.fetch_add(1) < 16) {
            still_queue_trace("still_queue iface session=%u stream=%u event=%u\n",
                    session, stream, event != nullptr);
            std::fflush(stderr);
        }
    }
    const auto raw_before=quark_read_native_lock_fields_v72(event);
    remember_requested_frame(event);
    const int result=real(iface, port, session, stream, event);
    const int saved_errno=errno;
    const char* raw_audit=std::getenv("QUARK_HAL3_NATIVE_LOCK_FIELDS_AUDIT_V72_TEST");
    if(raw_audit && std::strcmp(raw_audit,"1")==0 && raw_before.version==3 && raw_before.have_frame) {
        static std::atomic<unsigned> raw_rows{0};
        if(raw_rows.fetch_add(1)<128)
            still_queue_trace("iface_lock_fields_v72 session=%u frame=%u mask=%u ae_event32=%#x awb_event32=%#x rc=%d\n",
                raw_before.session,raw_before.frame,raw_before.present_mask,raw_before.ae_raw,raw_before.awb_raw,result);
    }
    errno=saved_errno;
    return result;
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
        const char* pair_audit=std::getenv("QUARK_HAL3_DIVERT_PAIR_AUDIT_TEST");
        if(pair_audit && std::strcmp(pair_audit,"1")==0) {
            static std::atomic<unsigned> pair_rows{0};
            if(pair_rows.fetch_add(1)<128)
                still_queue_trace("divert_pair_v69 first=%#x second=%#x empty=%d passes=%u flags=%#x single_passes=%u single_flags=%#x selected_single=%d\n",
                    identities[0],identities[1],empty,word(result,0),word(result,4),
                    single?word(single,0):0,single?word(single,4):0,
                    empty && single_ready && enabled && std::strcmp(enabled,"1")==0);
        }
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









// ARM32 ioctl arguments are forwarded unchanged. Trace only successful V4L2
// dequeues; preserve errno so the observer does not change caller behaviour.


// Opt-in isolation of automatic chroma downsampling in the diagnostic daemon.
// Installed ARM32 iface_util_decide_cds_update uses four core-register slots;
// return 0 is its normal successful no-update path. No session fields are changed.
extern "C" int iface_util_decide_cds_update(uintptr_t iface, uintptr_t id,
        uintptr_t argument2, uintptr_t stats) {
    // A live VFE format change can strand preview buffers after a flash JPEG.
    // Keep the initial chroma layout for rear photo graphs only.
    const bool rear_photo = quark_photo_cds::held();
    static std::atomic<bool> photo_was_active{false};
    if (photo_was_active.exchange(rear_photo, std::memory_order_relaxed) != rear_photo) {
        __android_log_print(ANDROID_LOG_INFO, tag, "quark_photo_cds suppress=%d", rear_photo);
    }
    if (rear_photo) return 0;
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
    static Fn real = reinterpret_cast<Fn>(original(
            "libmmcamera2_iface_modules.so", "iface_util_decide_cds_update"));
    static std::atomic<unsigned> resolution_logs_v190{0};
    static std::atomic<unsigned> call_logs_v190{0};
    const bool self_v190 = real == &iface_util_decide_cds_update;
    if (resolution_logs_v190.fetch_add(1) == 0) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "cds_original_probe_v190 resolved=%u self=%u address=%#x",
                real != nullptr, self_v190,
                real ? static_cast<unsigned>(reinterpret_cast<uintptr_t>(real)) : 0u);
    }
    if (!real || self_v190) return -1;
    const int rc_v190 = real(iface, id, argument2, stats);
    const unsigned seq_v190 = call_logs_v190.fetch_add(1);
    if (seq_v190 < 64) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "cds_original_probe_v190 call=%u iface=%#x id=%#x arg2=%#x stats=%#x rc=%d",
                seq_v190, static_cast<unsigned>(iface), static_cast<unsigned>(id),
                static_cast<unsigned>(argument2), static_cast<unsigned>(stats), rc_v190);
    }
    return rc_v190;
}

namespace {
using SensorProcess = int (*)(void*, unsigned, void*);
std::atomic<SensorProcess> original_sensor_process{nullptr};
// Sensor table layout verified against the Quark ARM32 sensor dispatcher.
bool has_imx220_hd60_mode(const void* control) {
    const auto read_pointer = [](const void* base, unsigned offset) {
        const unsigned char* pointer = nullptr;
        std::memcpy(&pointer, static_cast<const unsigned char*>(base) + offset,
                sizeof(pointer));
        return pointer;
    };
    const auto* sensor = read_pointer(control, 0);
    const auto* library = sensor ? read_pointer(sensor, 4) : nullptr;
    const auto* table = library ? read_pointer(library, 0x68) : nullptr;
    if (!table || (word(table, 4) & 0xffffu) != 5u) return false;
    const auto* modes = read_pointer(table, 0);
    if (!modes) return false;
    constexpr unsigned stride = 44;
    const auto* hd = modes + 3 * stride;
    return word(modes, 0) == (3936u << 16 | 5248u) &&
            word(modes + 2 * stride, 0) == (1476u << 16 | 2624u) &&
            word(hd, 0) == (738u << 16 | 1312u) &&
            word(hd, 4) == (786u << 16 | 5904u) &&
            word(hd, 8) == 294000000u && word(hd, 0x1c) == 2u;
}

int traced_sensor_process(void* control, unsigned event, void* data) {
    const auto real = original_sensor_process.load();
    if (!real) return -1;
    if (event == 32 && control && !quark_fhd60::selectSensor(control, event, has_imx220_hd60_mode(control)))
        return -ENODEV;
    // Exposure timing is fixed inside the profile-specific sensor callback.
    static std::atomic<unsigned> selector_payload_probe_v162{0};
    if ((event == 33 || event == 35 || event == 61) && data &&
            selector_payload_probe_v162.fetch_add(1) < 48) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_event_payload_v162 event=%u data=%p words=%#x,%#x,%#x,%#x",
                event, data, word(data, 0), word(data, 4),
                word(data, 8), word(data, 12));
    }

    static std::atomic<unsigned> selector_probe_v164{0};
    if ((event == 20 || event == 32) && data) {
        void* state_v161 = nullptr;
        if (event == 32 && control) {
            std::memcpy(&state_v161,
                    static_cast<unsigned char*>(control) + 4,
                    sizeof(state_v161));
        }
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_event_probe_v164 event=%u control=%p data=%p "
                "values=%#x,%#x,%#x hal=%u mode=%u",
                event, control, data, word(data, 0), word(data, 4), word(data, 8),
                state_v161 ? word(state_v161, 0x12c) : 0xffffffffu,
                state_v161 ? word(state_v161, 0x44) : 0xffffffffu);
    }

    static std::atomic<unsigned> calls{0};
    const bool trace_call = calls.fetch_add(1) < 128 || event == 20 || event == 32;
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
    if (event == 32 && control && data) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_selector_v141 decision width=%u height=%u mask=%#x",
                word(data, 0), word(data, 4), word(data, 8));
        void* state = nullptr;
        std::memcpy(&state, static_cast<unsigned char*>(control) + 4, sizeof(state));
        float fps = 0;
        if (state) std::memcpy(&fps, static_cast<unsigned char*>(state) + 0x38, sizeof(fps));
        // Installed handler reads requested dimensions at data+0/+4 and stream mask at +8.
        still_queue_trace("sensor_resolution_request width=%u height=%u mask=%#x fps=%.6f\n",
                word(data, 0), word(data, 4), word(data, 8), static_cast<double>(fps));
    }
    // Isolated comparison: installed SENSOR_SET_RESOLUTION (event 32) checks
    // private sensor HAL version only to choose its legacy or HAL3 selector.
    // Restore the value immediately after this synchronous call.
    void* selector_state = nullptr;
    uint32_t saved_hal_version = 0;
    bool legacy_selector_test = false;
    const char* selector_test = std::getenv("QUARK_HAL3_LEGACY_SENSOR_SELECTOR_TEST");
    const char* still_selector = std::getenv("QUARK_HAL3_NATIVE_STILL_SELECTOR_TEST");
    const bool native_still = event == 32 && data && still_selector &&
            std::strcmp(still_selector, "1") == 0 && (word(data, 8) & (1u << 3)) &&
            (word(data, 0) > 1280u || word(data, 4) > 720u);
    const char* preview_selector_force_enabled_v160 =
            std::getenv("QUARK_HAL3_PREVIEW_SELECTOR_FORCE_V160_TEST");
    const bool preview_selector_force_v160 = preview_selector_force_enabled_v160 &&
            std::strcmp(preview_selector_force_enabled_v160, "1") == 0 &&
            event == 32 && control && data &&
            word(data, 0) == 1440u && word(data, 4) == 1080u &&
            word(data, 8) == 0x2u;

    if (event == 32 && data) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_selector_gate_v184 legacy=%s still=%s native_still=%d "
                "force_v160=%d width=%u height=%u mask=%#x",
                selector_test ? selector_test : "unset",
                still_selector ? still_selector : "unset",
                native_still, preview_selector_force_v160,
                word(data, 0), word(data, 4), word(data, 8));
    }
    // Compare the native HAL3 selector for the known 1280x720 preview path.
    // Keep the legacy selector for larger still captures and all other modes.
    const bool native_preview_720p = event == 32 && data &&
            word(data, 0) == 1280u && word(data, 4) == 720u &&
            (word(data, 8) & 0xau) == 0xau;
    if (native_preview_720p) {
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_selector_v142 native 720p width=%u height=%u mask=%#x",
                word(data, 0), word(data, 4), word(data, 8));
    }
    // A JPEG in a video-snapshot configuration must retain the HAL3 selector.
    // The legacy video selector can choose a sensor mode smaller than the
    // JPEG dimensions (observed 2624x1968 for a 3264x2448 request).
    if (native_still) still_queue_trace("sensor_selector_v66 native_snapshot mask=%#x width=%u height=%u\n",
        word(data, 8),word(data, 0),word(data, 4));
    if (event == 32 && control && data && !native_still &&
            !preview_selector_force_v160 &&
            selector_test && std::strcmp(selector_test, "1") == 0) {
        std::memcpy(&selector_state, static_cast<unsigned char*>(control) + 4,
                sizeof(selector_state));
        if (selector_state) {
            saved_hal_version = word(selector_state, 0x12c);
            if (saved_hal_version == 3) {
                const uint32_t legacy = 1;
                std::memcpy(static_cast<unsigned char*>(selector_state) + 0x12c,
                        &legacy, sizeof(legacy));
                legacy_selector_test = true;
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "sensor_selector isolation v147: legacy selection for resolution request");
            }
        }
    }
    const char* photo_preview_legacy_test_v170 =
            std::getenv("QUARK_HAL3_PHOTO_PREVIEW_LEGACY_SELECTOR_TEST");
    if (event == 32 && control && data && photo_preview_legacy_test_v170 &&
            std::strcmp(photo_preview_legacy_test_v170, "1") == 0 &&
            word(data, 0) == 1920u && word(data, 4) == 1080u &&
            word(data, 8) == 0xau) {
        std::memcpy(&selector_state, static_cast<unsigned char*>(control) + 4,
                sizeof(selector_state));
        if (selector_state && word(selector_state, 0x12c) == 3) {
            saved_hal_version = 3;
            const uint32_t legacy_selector_v170 = 1;
            std::memcpy(static_cast<unsigned char*>(selector_state) + 0x12c,
                    &legacy_selector_v170, sizeof(legacy_selector_v170));
            legacy_selector_test = true;
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_selector_v170 exact photo request=1920x1080 mask=0xa selector=legacy");
        } else {
            __android_log_print(ANDROID_LOG_WARN, tag,
                    "sensor_selector_v170 skipped state=%p hal=%u",
                    selector_state, selector_state ? word(selector_state, 0x12c) : 0xffffffffu);
        }
    }
    void* selector_state_v168 = nullptr;
    uint32_t saved_hal_version_v168 = 0;
    bool legacy_selector_test_v168 = false;
    const bool preview_mode_probe_v155 = event == 32 && control && data &&
            still_selector && std::strcmp(still_selector, "1") == 0 &&
            word(data, 0) == 5248u && word(data, 4) == 3936u &&
            word(data, 8) == 0xau;
    const char* preview_mode_probe_enabled_v168 =
            std::getenv("QUARK_HAL3_PREVIEW_MODE_PROBE_V168_TEST");
    const bool preview_mode_probe_v168 = preview_mode_probe_enabled_v168 &&
            std::strcmp(preview_mode_probe_enabled_v168, "1") == 0 &&
            event == 32 && control && data && still_selector &&
            std::strcmp(still_selector, "1") == 0 &&
            word(data, 0) == 1440u && word(data, 4) == 1080u &&
            word(data, 8) == 0x2u;
    const bool preview_selector_probe_v168 =
            preview_mode_probe_v155 || preview_mode_probe_v168;
    uint32_t saved_width_v154 = 0, saved_height_v154 = 0;
    uint32_t saved_mask_v154 = 0;
    if (preview_selector_probe_v168) {
        std::memcpy(&saved_width_v154, data, sizeof(saved_width_v154));
        std::memcpy(&saved_height_v154,
                static_cast<unsigned char*>(data) + 4, sizeof(saved_height_v154));
        std::memcpy(&saved_mask_v154,
                static_cast<unsigned char*>(data) + 8, sizeof(saved_mask_v154));
        const uint32_t preview_width_v154 = 2624;
        const uint32_t preview_height_v154 = 1968;
        const uint32_t preview_mask_v154 = 0x2;
        std::memcpy(data, &preview_width_v154, sizeof(preview_width_v154));
        std::memcpy(static_cast<unsigned char*>(data) + 4,
                &preview_height_v154, sizeof(preview_height_v154));
        std::memcpy(static_cast<unsigned char*>(data) + 8,
                &preview_mask_v154, sizeof(preview_mask_v154));
        std::memcpy(&selector_state_v168, static_cast<unsigned char*>(control) + 4,
                sizeof(selector_state_v168));
        if (selector_state_v168) {
            saved_hal_version_v168 = word(selector_state_v168, 0x12c);
            if (saved_hal_version_v168 == 3 && preview_mode_probe_v155) {
                const uint32_t legacy_selector_v155 = 1;
                std::memcpy(static_cast<unsigned char*>(selector_state_v168) + 0x12c,
                        &legacy_selector_v155, sizeof(legacy_selector_v155));
                legacy_selector_test_v168 = true;
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "sensor_mode_probe_v169 selector=legacy");
            }
        }
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_mode_probe_v169 input=preview-or-still target=2624x1968 mask=0x2 hal3_for_preview=1");
    }
        uint32_t saved_preview_width_v160=0, saved_preview_height_v160=0;
    const bool preview_selector_mode_v160=preview_selector_force_v160 && !preview_mode_probe_v168;
    if(preview_selector_mode_v160) {
        std::memcpy(&saved_preview_width_v160,data,sizeof(saved_preview_width_v160));
        std::memcpy(&saved_preview_height_v160,
                static_cast<unsigned char*>(data)+4,sizeof(saved_preview_height_v160));
        const uint32_t selector_width_v160=1312;
        const uint32_t selector_height_v160=738;
        std::memcpy(data,&selector_width_v160,sizeof(selector_width_v160));
        std::memcpy(static_cast<unsigned char*>(data)+4,
                &selector_height_v160,sizeof(selector_height_v160));
        __android_log_print(ANDROID_LOG_INFO,tag,
                "sensor_selector_v161 input original=1440x1080 selector=1312x738 mask=0x2 native_hal3=1");
    }
    void* state_intent_v163 = nullptr;
    uint32_t saved_intent_v163 = 0;
    bool changed_intent_v163 = false;
    if ((preview_selector_mode_v160 || preview_mode_probe_v168) && control) {
        std::memcpy(&state_intent_v163,
                static_cast<unsigned char*>(control) + 4,
                sizeof(state_intent_v163));
        if (state_intent_v163 && word(state_intent_v163, 0x130) == 1) {
            saved_intent_v163 = 1;
            const uint32_t disabled_v163 = 0;
            std::memcpy(static_cast<unsigned char*>(state_intent_v163) + 0x130,
                    &disabled_v163, sizeof(disabled_v163));
            changed_intent_v163 = true;
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_fullfov_probe_v163 temporary intent=0 for preview selector");
        } else if (state_intent_v163) {
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_fullfov_probe_v163 skipped state_intent=%u",
                    word(state_intent_v163, 0x130));
        }
    }
void* fps_probe_state_v167 = nullptr;
float fps_probe_before_v167 = 0.0f;
bool fps_probe_active_v167 = false;
if (event == 32 && control && data &&
        ((word(data, 0) == 1440u && word(data, 4) == 1080u) ||
         (word(data, 0) == 1312u && word(data, 4) == 738u)) &&
        word(data, 8) == 0x2u) {
    std::memcpy(&fps_probe_state_v167,
            static_cast<unsigned char*>(control) + 4,
            sizeof(fps_probe_state_v167));
    if (fps_probe_state_v167) {
        std::memcpy(&fps_probe_before_v167,
                static_cast<unsigned char*>(fps_probe_state_v167) + 0x38,
                sizeof(fps_probe_before_v167));
        const float target_fps_v167 = 24.7f;
        std::memcpy(static_cast<unsigned char*>(fps_probe_state_v167) + 0x38,
                &target_fps_v167, sizeof(target_fps_v167));
        fps_probe_active_v167 = true;
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_fps_selector_probe_v167 before=%.3f target=24.700",
                static_cast<double>(fps_probe_before_v167));
    }
}

    void* preview_state_v172 = nullptr;
    uint32_t preview_saved_hal_v172 = 0;
    uint32_t preview_saved_mode_v172 = 0;
    float preview_saved_fps_v172 = 0.0f;
    bool preview_legacy_active_v172 = false;
    if (event == 32 && control && data &&
            word(data, 0) == 2624u && word(data, 4) == 1968u && word(data, 8) == 0x2u) {
        std::memcpy(&preview_state_v172,
                static_cast<unsigned char*>(control) + 4,
                sizeof(preview_state_v172));
        if (preview_state_v172 &&
            (word(preview_state_v172, 0x44) == 0 ||
             word(preview_state_v172, 0x44) == 8)) {
            std::memcpy(&preview_saved_hal_v172,
                    static_cast<unsigned char*>(preview_state_v172) + 0x12c,
                    sizeof(preview_saved_hal_v172));
            std::memcpy(&preview_saved_mode_v172,
                    static_cast<unsigned char*>(preview_state_v172) + 0x44,
                    sizeof(preview_saved_mode_v172));
            std::memcpy(&preview_saved_fps_v172,
                    static_cast<unsigned char*>(preview_state_v172) + 0x38,
                    sizeof(preview_saved_fps_v172));
            const char* preview_legacy_enabled_v179 =
                    std::getenv("QUARK_HAL3_PREVIEW_LEGACY_SELECTOR_V179_TEST");
            if (preview_legacy_enabled_v179 &&
                    std::strcmp(preview_legacy_enabled_v179, "1") == 0 &&
                    ((preview_saved_fps_v172 >= 12.48f && preview_saved_fps_v172 <= 12.50f) ||
                     (preview_saved_fps_v172 >= 29.9f && preview_saved_fps_v172 <= 30.1f))) {
                const uint32_t legacy_selector_v172 = 1;
                const float target_fps_v172 = 24.7f;
                std::memcpy(static_cast<unsigned char*>(preview_state_v172) + 0x12c,
                        &legacy_selector_v172, sizeof(legacy_selector_v172));
                std::memcpy(static_cast<unsigned char*>(preview_state_v172) + 0x38,
                        &target_fps_v172, sizeof(target_fps_v172));
                preview_legacy_active_v172 = true;
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "sensor_preview_legacy_selector_v179 before mode=%u fps=%.3f target=24.700",
                        preview_saved_mode_v172,
                        static_cast<double>(preview_saved_fps_v172));
            }
        }
    }

    void* dimension_state_v177 = nullptr;
    uint32_t dimension_saved_hal_v177 = 0;
    uint32_t dimension_saved_mode_v177 = 0;
    bool dimension_legacy_active_v177 = false;
    if (event == 20 && control) {
        std::memcpy(&dimension_state_v177,
                static_cast<unsigned char*>(control) + 4,
                sizeof(dimension_state_v177));
        if (dimension_state_v177 &&
                word(dimension_state_v177, 0x12c) == 3 &&
                word(dimension_state_v177, 0x44) == 8) {
            dimension_saved_hal_v177 = word(dimension_state_v177, 0x12c);
            dimension_saved_mode_v177 = word(dimension_state_v177, 0x44);
            const uint32_t legacy_hal_v177 = 1;
            std::memcpy(static_cast<unsigned char*>(dimension_state_v177) + 0x12c,
                    &legacy_hal_v177, sizeof(legacy_hal_v177));
            dimension_legacy_active_v177 = true;
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_dimension_legacy_probe_v177 before hal=3 mode=8");
        }
    }
    uint32_t original_mode_data_v181 = 0;
    void* initial_mode_state_v181 = nullptr;
    bool initial_mode_data_active_v181 = false;
    if (event == 28 && control && data && still_selector &&
            std::strcmp(still_selector, "1") == 0 && word(data, 0) == 0) {
        std::memcpy(&initial_mode_state_v181,
                static_cast<unsigned char*>(control) + 4,
                sizeof(initial_mode_state_v181));
        if (initial_mode_state_v181 &&
                word(initial_mode_state_v181, 0x12c) == 0 &&
                word(initial_mode_state_v181, 0x44) == 0 &&
                word(initial_mode_state_v181, 0x130) == 0) {
            std::memcpy(&original_mode_data_v181, data,
                    sizeof(original_mode_data_v181));
            const uint32_t target_mode_v181 = 1;
            std::memcpy(data, &target_mode_v181, sizeof(target_mode_v181));
            initial_mode_data_active_v181 = true;
            __android_log_print(ANDROID_LOG_INFO, tag,
                    "sensor_initial_data_probe_v181 input=%u target=1",
                    original_mode_data_v181);
        }
    }
    const char* geometry_test_v172 =
            std::getenv("QUARK_HAL3_PHOTO_PREVIEW_GEOMETRY_TEST");
    const bool photo_preview_geometry_v172 = event == 32 && control && data &&
            geometry_test_v172 && std::strcmp(geometry_test_v172, "1") == 0 &&
            ((word(data, 0) == 1920u && word(data, 4) == 1080u && word(data, 8) == 0xau) || (word(data, 0) == 1440u && word(data, 4) == 1080u && word(data, 8) == 0x2u));
    uint32_t saved_width_v172 = 0, saved_height_v172 = 0, saved_mask_v172 = 0;
    if (photo_preview_geometry_v172) {
        std::memcpy(&saved_width_v172, data, sizeof(saved_width_v172));
        std::memcpy(&saved_height_v172,
                static_cast<unsigned char*>(data) + 4, sizeof(saved_height_v172));
        std::memcpy(&saved_mask_v172,
                static_cast<unsigned char*>(data) + 8, sizeof(saved_mask_v172));
        const uint32_t selector_width_v172 = 1312;
        const uint32_t selector_height_v172 = 738;
        const uint32_t selector_mask_v172 = 0x2;
        std::memcpy(data, &selector_width_v172, sizeof(selector_width_v172));
        std::memcpy(static_cast<unsigned char*>(data) + 4,
                &selector_height_v172, sizeof(selector_height_v172));
        std::memcpy(static_cast<unsigned char*>(data) + 8,
                &selector_mask_v172, sizeof(selector_mask_v172));
    }
    // Test only while the 720p60 probe owns the camera.
    unsigned char* hd60_state = nullptr;
    uint32_t hd60_saved_version = 0, hd60_saved_hfr = 0;
    float hd60_saved_request_fps = 0.0f;
    if (event == 32 && control && data &&
            quark_front_scope::held(QUARK_HD60_SCOPE)) {
        const uint32_t width = word(data, 0);
        const uint32_t height = word(data, 4);
        const uint32_t mask = word(data, 8);
        if (width == 1280 && height == 720 && mask == 0x12u &&
                has_imx220_hd60_mode(control)) {
            std::memcpy(&hd60_state, static_cast<unsigned char*>(control) + 4,
                    sizeof(hd60_state));
            if (hd60_state) {
                hd60_saved_version = word(hd60_state, 0x12c);
                hd60_saved_hfr = word(hd60_state, 0x70);
                if ((hd60_saved_version == 1 || hd60_saved_version == 3) &&
                        hd60_saved_hfr == 0) {
                    std::memcpy(&hd60_saved_request_fps, hd60_state + 0x34,
                            sizeof(hd60_saved_request_fps));
                    const float requested_fps = 60.0f;
                    const uint32_t hfr_60 = 1;  // CAM_HFR_MODE_60FPS
                    const uint32_t legacy_selector = 1;
                    std::memcpy(hd60_state + 0x34, &requested_fps, sizeof(requested_fps));
                    std::memcpy(hd60_state + 0x70, &hfr_60, sizeof(hfr_60));
                    std::memcpy(hd60_state + 0x12c, &legacy_selector, sizeof(legacy_selector));
                } else {
                    hd60_state = nullptr;
                }
            }
        }
        __android_log_print(ANDROID_LOG_INFO, tag,
                "quark_hd60_selector request=%ux%u mask=%#x applied=%d",
                width, height, mask, hd60_state != nullptr);
    }
    const int rc = real(control, event, data);
    if (hd60_state) {
        std::memcpy(hd60_state + 0x34, &hd60_saved_request_fps,
                sizeof(hd60_saved_request_fps));
        std::memcpy(hd60_state + 0x70, &hd60_saved_hfr, sizeof(hd60_saved_hfr));
        std::memcpy(hd60_state + 0x12c, &hd60_saved_version, sizeof(hd60_saved_version));
        float mode_fps = 0.0f;
        std::memcpy(&mode_fps, hd60_state + 0x38, sizeof(mode_fps));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "quark_hd60_selector result=%d mode=%u mode_fps=%.2f",
                rc, word(hd60_state, 0x44), static_cast<double>(mode_fps));
    }
    if (photo_preview_geometry_v172) {
        void* state_v172 = nullptr;
        std::memcpy(&state_v172, static_cast<unsigned char*>(control) + 4,
                sizeof(state_v172));
        const uint32_t selected_mode_v172 =
                state_v172 ? word(state_v172, 0x44) : 0xffffffffu;
        std::memcpy(data, &saved_width_v172, sizeof(saved_width_v172));
        std::memcpy(static_cast<unsigned char*>(data) + 4,
                &saved_height_v172, sizeof(saved_height_v172));
        std::memcpy(static_cast<unsigned char*>(data) + 8,
                &saved_mask_v172, sizeof(saved_mask_v172));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_preview_geometry_v172 original=%ux%u mask=%#x selector=1312x738/0x2 mode=%u rc=%d restored=1",
                saved_width_v172, saved_height_v172, saved_mask_v172, selected_mode_v172, rc);
    }

    if (initial_mode_data_active_v181) {
        const uint32_t programmed_mode_v181 =
                word(initial_mode_state_v181, 0x44);
        std::memcpy(data, &original_mode_data_v181,
                sizeof(original_mode_data_v181));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_initial_data_probe_v181 rc=%d programmed=%u data_restored=%u",
                rc, programmed_mode_v181, original_mode_data_v181);
    }

    if (dimension_legacy_active_v177) {
        const uint32_t selected_mode_v177 = word(dimension_state_v177, 0x44);
        if (rc != 0 || selected_mode_v177 >= 8) {
            std::memcpy(static_cast<unsigned char*>(dimension_state_v177) + 0x44,
                    &dimension_saved_mode_v177, sizeof(dimension_saved_mode_v177));
        }
        std::memcpy(static_cast<unsigned char*>(dimension_state_v177) + 0x12c,
                &dimension_saved_hal_v177, sizeof(dimension_saved_hal_v177));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_dimension_legacy_probe_v177 rc=%d selected_mode=%u restored_hal=%u",
                rc, selected_mode_v177, dimension_saved_hal_v177);
    }


    if (preview_legacy_active_v172) {
        uint32_t selected_mode_v172 = word(preview_state_v172, 0x44);
        float selected_fps_v172 = 0.0f;
        std::memcpy(&selected_fps_v172,
                static_cast<unsigned char*>(preview_state_v172) + 0x38,
                sizeof(selected_fps_v172));
        const bool accepted_v172 = rc == 0 && selected_mode_v172 == 1;
        const uint32_t restore_hal_v172 = preview_saved_hal_v172;
        std::memcpy(static_cast<unsigned char*>(preview_state_v172) + 0x12c,
                &restore_hal_v172, sizeof(restore_hal_v172));
        if (accepted_v172) {
            const float selected_target_fps_v176 = 24.7f;
            std::memcpy(static_cast<unsigned char*>(preview_state_v172) + 0x38,
                    &selected_target_fps_v176, sizeof(selected_target_fps_v176));
            selected_fps_v172 = selected_target_fps_v176;
        }
        if (!accepted_v172) {
            std::memcpy(static_cast<unsigned char*>(preview_state_v172) + 0x44,
                    &preview_saved_mode_v172, sizeof(preview_saved_mode_v172));
            std::memcpy(static_cast<unsigned char*>(preview_state_v172) + 0x38,
                    &preview_saved_fps_v172, sizeof(preview_saved_fps_v172));
        }
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_preview_legacy_selector_v179 rc=%d mode=%u fps=%.3f accepted=%d",
                rc, selected_mode_v172, static_cast<double>(selected_fps_v172),
                accepted_v172);
    }


    // Diagnóstico restrito ao preview traseiro observado: substitui o fallback
    // IMX220 de 12,49 FPS pelo modo 1 de 24,7 FPS.
    if (rc == 0 && event == 32 && control && data &&
            word(data, 0) == 1440u && word(data, 4) == 1080u &&
            word(data, 8) == 0x12u) {
        void* preview_state_v170 = nullptr;
        std::memcpy(&preview_state_v170,
                static_cast<unsigned char*>(control) + 4,
                sizeof(preview_state_v170));
        if (preview_state_v170 && word(preview_state_v170, 0x44) == 0) {
            float preview_fps_v170 = 0.0f;
            std::memcpy(&preview_fps_v170,
                    static_cast<unsigned char*>(preview_state_v170) + 0x38,
                    sizeof(preview_fps_v170));
            if (preview_fps_v170 >= 12.48f && preview_fps_v170 <= 12.50f) {
                const uint32_t preview_mode_v170 = 1;
                const float preview_target_fps_v170 = 24.7f;
                std::memcpy(static_cast<unsigned char*>(preview_state_v170) + 0x44,
                        &preview_mode_v170, sizeof(preview_mode_v170));
                std::memcpy(static_cast<unsigned char*>(preview_state_v170) + 0x38,
                        &preview_target_fps_v170, sizeof(preview_target_fps_v170));
                __android_log_print(ANDROID_LOG_INFO, tag,
                        "sensor_preview_force_mode1_v171 old_fps=%.3f mode=1 fps=24.700",
                        static_cast<double>(preview_fps_v170));
            }
        }
    }

    if (legacy_selector_test_v168) {
        std::memcpy(static_cast<unsigned char*>(selector_state_v168) + 0x12c,
                &saved_hal_version_v168, sizeof(saved_hal_version_v168));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_mode_probe_v169 restored hal=%u mode=%u rc=%d",
                saved_hal_version_v168, word(selector_state_v168, 0x44), rc);
    }
if (fps_probe_active_v167) {
    float fps_after_v167 = 0.0f;
    std::memcpy(&fps_after_v167,
            static_cast<unsigned char*>(fps_probe_state_v167) + 0x38,
            sizeof(fps_after_v167));
    if (rc != 0) {
        std::memcpy(static_cast<unsigned char*>(fps_probe_state_v167) + 0x38,
                &fps_probe_before_v167, sizeof(fps_probe_before_v167));
        fps_after_v167 = fps_probe_before_v167;
    }
    __android_log_print(ANDROID_LOG_INFO, tag,
            "sensor_fps_selector_probe_v167 mode=%u rc=%d fps_after=%.3f",
            word(fps_probe_state_v167, 0x44), rc,
            static_cast<double>(fps_after_v167));
}

    if (changed_intent_v163) {
        const uint32_t mode_v163 = word(state_intent_v163, 0x44);
        const uint32_t intent_during_v163 = word(state_intent_v163, 0x130);
        std::memcpy(static_cast<unsigned char*>(state_intent_v163) + 0x130,
                &saved_intent_v163, sizeof(saved_intent_v163));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_fullfov_probe_v163 result mode=%u intent_during=%u restored=%u rc=%d",
                mode_v163, intent_during_v163, word(state_intent_v163, 0x130), rc);
    }

    if(preview_selector_mode_v160) {
        std::memcpy(data,&saved_preview_width_v160,sizeof(saved_preview_width_v160));
        std::memcpy(static_cast<unsigned char*>(data)+4,
                &saved_preview_height_v160,sizeof(saved_preview_height_v160));
    }

    if (preview_selector_probe_v168) {
        std::memcpy(data, &saved_width_v154, sizeof(saved_width_v154));
        std::memcpy(static_cast<unsigned char*>(data) + 4,
                &saved_height_v154, sizeof(saved_height_v154));
        std::memcpy(static_cast<unsigned char*>(data) + 8,
                &saved_mask_v154, sizeof(saved_mask_v154));
        void* state_v153 = nullptr;
        std::memcpy(&state_v153, static_cast<unsigned char*>(control) + 4,
                sizeof(state_v153));
        __android_log_print(ANDROID_LOG_INFO, tag,
                "sensor_mode_probe_v169 result mode=%u",
                state_v153 ? word(state_v153, 0x44) : 0xffffffffu);
    }
    if (event == 32 && control) {
        void* state = nullptr;
        std::memcpy(&state, static_cast<unsigned char*>(control) + 4, sizeof(state));
        if (state) still_queue_trace("sensor_resolution_selected mode=%u result=%d\n", word(state, 0x44), rc);
    }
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
        still_queue_trace("sensor_geometry_v66 mode=%u width=%u height=%u\n",
            state ? word(state,0x44) : 0xffffffffu,word(data,4),word(data,8));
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
    static std::atomic<unsigned> init_traces{0};
    if (init_traces.fetch_add(1) < 16)
        __android_log_print(ANDROID_LOG_INFO, tag, "sensor_mode_v141 init rc=%d table=%p", rc, table);
    if (rc == 0 && table) {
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
using ActuatorProcess = int (*)(void*, unsigned, void*);
std::atomic<ActuatorProcess> original_actuator_process{nullptr};
int traced_actuator_process(void* control, unsigned event, void* data) {
    const auto real = original_actuator_process.load();
    if (!real) return -1;
    static std::atomic<unsigned> calls{0};
    const bool trace = calls.fetch_add(1) < 128;
    uint16_t before = 0, after = 0;
    // Installed dispatcher event 79 returns this exact 16-bit position field.
    if (trace && control) std::memcpy(&before, static_cast<unsigned char*>(control) + 0x16, sizeof(before));
    int16_t step_before = 0, step_after = 0;
    // Installed move handler reads and updates the signed step at control+0xc.
    if (trace && control) std::memcpy(&step_before, static_cast<unsigned char*>(control) + 0xc, sizeof(step_before));
    const int result = real(control, event, data);



    if (trace && control) std::memcpy(&step_after, static_cast<unsigned char*>(control) + 0xc, sizeof(step_after));
    if (trace) still_queue_trace("actuator_step event=%u before=%d after=%d\n", event, step_before, step_after);
    if (trace && control) std::memcpy(&after, static_cast<unsigned char*>(control) + 0x16, sizeof(after));
    if (trace) still_queue_trace("actuator_observer event=%u result=%d position_before=%u position_after=%u\n",
            event, result, before, after);
    return result;
}
}
extern "C" int actuator_sub_module_init(void* table) {
    using Fn = int (*)(void*);
    static Fn real = reinterpret_cast<Fn>(original("libmmcamera2_sensor_modules.so", "actuator_sub_module_init"));
    if (!real) return -1;
    const int result = real(table);
    const char* enabled = std::getenv("QUARK_HAL3_TRACE_3A_TEST");
    if (result == 0 && table && enabled && std::strcmp(enabled, "1") == 0) {
        ActuatorProcess process = nullptr;
        std::memcpy(&process, static_cast<unsigned char*>(table) + 4, sizeof(process));
        Dl_info info{};
        if (process && dladdr(reinterpret_cast<void*>(process), &info) && info.dli_fbase &&
                reinterpret_cast<uintptr_t>(process) - reinterpret_cast<uintptr_t>(info.dli_fbase) == 0x11fd1u) {
            original_actuator_process.store(process);
            ActuatorProcess observer = traced_actuator_process;
            std::memcpy(static_cast<unsigned char*>(table) + 4, &observer, sizeof(observer));
            still_queue_trace("actuator_observer installed verified_dispatcher=0x11fd1\n");
        } else still_queue_trace("actuator_observer skipped dispatcher_mismatch\n");
    }
    return result;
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
    const int result = real(manager, request);
    const char* still_trace = std::getenv("QUARK_HAL3_STILL_QUEUE_TRACE");
    if (still_trace && std::strcmp(still_trace, "1") == 0 && request)
        still_queue_trace("still_image buffers session=%u stream=%#x total=%u current=%u native=%u result=%d\n",
                word(request, 8), word(request, 4), word(request, 0x10),
                word(request, 0x14), word(request, 0x124), result);
    return result;
}

// The verified stock library imports all three AF functions through its PLT.
// Never touch Bionic mutex internals or replace a system/vendor library.
namespace {
QuarkAfLifetimeV64 af_lifetime_v64;
std::mutex af_native_lifecycle_v64;
bool af_lifetime_enabled_v64() {
    const char* flag=std::getenv("QUARK_HAL3_AF_LIFETIME_TEST");
    return flag && std::strcmp(flag,"1")==0;
}
void af_lifetime_trace_v64(const char* event) {
    const auto n=af_lifetime_v64.counts();
    still_queue_trace("af_lifetime_v64 event=%s registered=%u destroyed=%u accepted=%u rejected=%u unknown=%u inflight=%u timeouts=%u\n",
        event,n.registered,n.destroyed,n.accepted,n.rejected,n.unknown,n.inflight,n.timeouts);
}
void af_abi_guard_v64(void* function,uintptr_t offset,const unsigned char* expected) {
    Dl_info owner{};const uintptr_t address=reinterpret_cast<uintptr_t>(function);
    if(sizeof(void*)!=4 || !function || !dladdr(function,&owner) || !owner.dli_fbase ||
            address-reinterpret_cast<uintptr_t>(owner.dli_fbase)!=offset ||
            std::memcmp(reinterpret_cast<const void*>(address&~uintptr_t(1)),expected,8)!=0) {
        still_queue_trace("af_lifetime_v64 abi_guard=unsupported offset=%#lx\n",static_cast<unsigned long>(offset));
        std::abort();
    }
}
}
extern "C" void* q3a_thread_af_init() {
    using Fn=void* (*)();
    static Fn real=reinterpret_cast<Fn>(original("libmmcamera2_stats_modules.so","q3a_thread_af_init"));
    if(!real || real==&q3a_thread_af_init)std::abort();
    if(!af_lifetime_enabled_v64())return real();
    const unsigned char prefix[]={0x70,0xb5,0x10,0x20,0xfd,0xf7,0xd8,0xea};af_abi_guard_v64(reinterpret_cast<void*>(real),0x5d75,prefix);
    std::lock_guard<std::mutex> lifecycle(af_native_lifecycle_v64);
    void* wrapper=real();
    if(wrapper) {
        // ARM32 q3a_thread_af_init allocates a 16-byte owner whose first word
        // is the 36-byte queue/mutex object; validated against this exact ELF.
        void* data=nullptr;std::memcpy(&data,wrapper,sizeof(data));
        if(!af_lifetime_v64.activate(wrapper,data)) {af_lifetime_trace_v64("init_error");std::abort();}
        af_lifetime_trace_v64("init");
    }
    return wrapper;
}
extern "C" int q3a_af_thread_en_q_msg(void* data,void* message) {
    using Fn=int (*)(void*,void*);
    static Fn real=reinterpret_cast<Fn>(original("libmmcamera2_stats_modules.so","q3a_af_thread_en_q_msg"));
    if(!real || real==&q3a_af_thread_en_q_msg)std::abort();
    if(!af_lifetime_enabled_v64())return real(data,message);
    const unsigned char prefix[]={0xf7,0xb5,0x6,0x46,0xc,0x46,0x1,0xb1};af_abi_guard_v64(reinterpret_cast<void*>(real),0x5c69,prefix);
    auto lease=af_lifetime_v64.acquire(data);
    if(!lease) {
        af_lifetime_trace_v64("reject");
        // Native NULL-data path frees its own message and returns FALSE,
        // without reading the freed/destroyed queue or guessing its allocator.
        return real(nullptr,message);
    }
    return real(data,message);
}
extern "C" void q3a_thread_af_deinit(void* wrapper) {
    using Fn=void (*)(void*);
    static Fn real=reinterpret_cast<Fn>(original("libmmcamera2_stats_modules.so","q3a_thread_af_deinit"));
    if(!real || real==&q3a_thread_af_deinit)std::abort();
    if(!af_lifetime_enabled_v64()){real(wrapper);return;}
    const unsigned char prefix[]={0x10,0xb5,0x4,0x46,0x0,0x68,0x14,0x30};af_abi_guard_v64(reinterpret_cast<void*>(real),0x5af7,prefix);
    std::lock_guard<std::mutex> lifecycle(af_native_lifecycle_v64);
    if(!af_lifetime_v64.begin_destroy(wrapper,std::chrono::milliseconds(1000))) {
        af_lifetime_trace_v64("destroy_error");std::abort();
    }
    // No registry lock is held inside native teardown, so workers can reject
    // late messages without deadlocking a join performed by the native code.
    real(wrapper);
    if(!af_lifetime_v64.finish_destroy(wrapper)){af_lifetime_trace_v64("finish_error");std::abort();}
    af_lifetime_trace_v64("destroy");
}
