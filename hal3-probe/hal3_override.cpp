#include "../hal3-integration/StillRequestMetadata.h"
#include <atomic>
#include <sys/stat.h>
#include <cstdarg>
#include <camera/CameraMetadata.h>
#include <hardware/camera3.h>
#include <log/log.h>
#include <cutils/trace.h>
#include <sys/system_properties.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace {
// The daemon appends fixed-width records. Keep reads bounded while following
// the newest complete entries, including after long-running preview.
off_t request_map_tail_offset(int fd, size_t record_size, size_t capacity) {
    struct stat info {};
    if (fstat(fd, &info) != 0 || info.st_size <= 0) return 0;
    const off_t stride = static_cast<off_t>(record_size);
    const off_t length = info.st_size - info.st_size % stride;
    const off_t span = static_cast<off_t>(capacity);
    const off_t offset = length > span ? length - span : 0;
    static std::atomic<bool> logged{false};
    if (offset && !logged.exchange(true, std::memory_order_relaxed))
        ALOGD("quark_hal3_request_map_tail enabled");
    return offset;
}
template <typename Function>
Function resolve(const char* name) {
    auto function = reinterpret_cast<Function>(dlsym(RTLD_NEXT, name));
    if (function == nullptr) {
        // Late module loading may place the real dependency before this shim.
        // dlsym on the original library handle avoids relying only on load order.
        static void* camera_client = dlopen("libcamera_client.so", RTLD_NOW | RTLD_LOCAL);
        static void* cutils = dlopen("libcutils.so", RTLD_NOW | RTLD_LOCAL);
        void* original = std::strcmp(name, "property_get") == 0 ? cutils : camera_client;
        if (original) function = reinterpret_cast<Function>(dlsym(original, name));
    }
    if (function == nullptr) {
        std::fprintf(stderr, "HAL3 shim: missing %s\n", name);
        std::abort();
    }
    return function;
}

struct Shadow {
    alignas(android::CameraMetadata) unsigned char storage[sizeof(android::CameraMetadata)];
    std::mutex lock;
};

void* vendor_dso = nullptr;
std::mutex registry_lock;
std::unordered_map<void*, std::shared_ptr<Shadow>> registry;

bool from_camera_blob(void* caller) {
    Dl_info info{};
    if (!dladdr(caller, &info) || !info.dli_fname) return false;
    const char* file = std::strrchr(info.dli_fname, '/');
    const char* image = file ? file + 1 : info.dli_fname;
    return std::strcmp(image, "camera.vendor.apq8084.so") == 0 ||
            std::strcmp(image, "camera.apq8084.so") == 0;
}

std::shared_ptr<Shadow> lookup(void* object) {
    std::lock_guard<std::mutex> guard(registry_lock);
    const auto entry = registry.find(object);
    return entry == registry.end() ? nullptr : entry->second;
}

template <typename Function, typename... Args>
auto forward(Function real, void* object, Args&&... args) {
    const auto shadow = lookup(object);
    if (shadow == nullptr) return real(object, std::forward<Args>(args)...);
    std::lock_guard<std::mutex> guard(shadow->lock);
    return real(shadow->storage, std::forward<Args>(args)...);
}
}

extern "C" int property_get(const char* key, char* value, const char* default_value) {
    if (std::strcmp(key, "persist.camera.HAL3.enabled") == 0) {
        std::memcpy(value, "1", 2);
        std::fputs("HAL3 probe: intercepted property_get\n", stderr);
        return 1;
    }
    using PropertyGet = int (*)(const char*, char*, const char*);
    static const auto real = resolve<PropertyGet>("property_get");
    return real(key, value, default_value);
}

extern "C" void _ZN7android14CameraMetadataC1Ev(void* object) {
    using Constructor = void (*)(void*);
    static const auto real = resolve<Constructor>("_ZN7android14CameraMetadataC1Ev");
    if (!from_camera_blob(__builtin_return_address(0))) {
        real(object);
        return;
    }
    const auto shadow = std::make_shared<Shadow>();
    real(shadow->storage);
    std::lock_guard<std::mutex> guard(registry_lock);
    if (!registry.emplace(object, shadow).second) std::abort();
    std::fputs("HAL3 shim: shadow constructed\n", stderr);
}

extern "C" void _ZN7android14CameraMetadataD1Ev(void* object) {
    using Destructor = void (*)(void*);
    static const auto real = resolve<Destructor>("_ZN7android14CameraMetadataD1Ev");
    forward(real, object);
    std::lock_guard<std::mutex> guard(registry_lock);
    registry.erase(object);
}

#define SHIM_UPDATE(symbol, type) \
    extern "C" int symbol(void* object, unsigned tag, const type* data, unsigned count) { \
        using Update = int (*)(void*, unsigned, const type*, unsigned); \
        static const auto real = resolve<Update>(#symbol); \
        const int status = forward(real, object, tag, data, count); \
        if (status != 0) std::fprintf(stderr, "HAL3 shim: update tag=0x%x rc=%d\n", tag, status); \
        return status; \
    }

SHIM_UPDATE(_ZN7android14CameraMetadata6updateEjPKhj, unsigned char)
SHIM_UPDATE(_ZN7android14CameraMetadata6updateEjPKij, int)
SHIM_UPDATE(_ZN7android14CameraMetadata6updateEjPKxj, long long)
SHIM_UPDATE(_ZN7android14CameraMetadata6updateEjPKfj, float)
SHIM_UPDATE(_ZN7android14CameraMetadata6updateEjPKdj, double)
SHIM_UPDATE(_ZN7android14CameraMetadata6updateEjPK24camera_metadata_rationalj,
             camera_metadata_rational_t)

extern "C" void* _ZN7android14CameraMetadata7releaseEv(void* object) {
    using Release = void* (*)(void*);
    static const auto real = resolve<Release>("_ZN7android14CameraMetadata7releaseEv");
    void* result = forward(real, object);
    std::fprintf(stderr, "HAL3 shim: release=%s\n", result ? "present" : "null");
    return result;
}

extern "C" int _ZN7android14CameraMetadata6updateEjRKNS_7String8E(
        void* object, unsigned tag, const android::String8& text) {
    using Update = int (*)(void*, unsigned, const android::String8&);
    static const auto real = resolve<Update>("_ZN7android14CameraMetadata6updateEjRKNS_7String8E");
    return forward(real, object, tag, text);
}

extern "C" camera_metadata_entry_t _ZN7android14CameraMetadata4findEj(
        void* object, unsigned tag) {
    using Find = camera_metadata_entry_t (*)(void*, unsigned);
    static const auto real = resolve<Find>("_ZN7android14CameraMetadata4findEj");
    return forward(real, object, tag);
}

extern "C" bool _ZNK7android14CameraMetadata6existsEj(void* object, unsigned tag) {
    using Exists = bool (*)(void*, unsigned);
    static const auto real = resolve<Exists>("_ZNK7android14CameraMetadata6existsEj");
    return forward(real, object, tag);
}

extern "C" void* _ZN7android14CameraMetadataaSEPK15camera_metadata(
        void* object, const camera_metadata_t* metadata) {
    using Assign = void* (*)(void*, const camera_metadata_t*);
    static const auto real = resolve<Assign>("_ZN7android14CameraMetadataaSEPK15camera_metadata");
    forward(real, object, metadata);
    return object;
}


extern "C" void quark_hal3_install_jpeg_compat(void* handle);

extern "C" void quark_hal3_set_vendor_handle(void* handle) {
    vendor_dso = handle;
    quark_hal3_install_jpeg_compat(handle);
}

// Experimental priming for the one-frame probe. Index zero is reserved for
// the request itself. The extra buffers must never be used in the ROM shim.
extern "C" int _ZNK7qcamera21QCamera3GrallocMemory11getRegFlagsEPh(
        const void* object, unsigned char* flags) {
    using GetFlags = int (*)(const void*, unsigned char*);
    const auto real = reinterpret_cast<GetFlags>(vendor_dso ? dlsym(vendor_dso,
                        "_ZNK7qcamera21QCamera3GrallocMemory11getRegFlagsEPh") : nullptr);
    if (real == nullptr || real == &_ZNK7qcamera21QCamera3GrallocMemory11getRegFlagsEPh) {
        std::fputs("HAL3 prime: original getRegFlags unavailable from vendor handle\n", stderr);
        return -ENOSYS;
    }
    const int result = real(object, flags);
    const char* enabled = std::getenv("QUARK_HAL3_PRIME_TEST");
    if (result != 0 || flags == nullptr || enabled == nullptr ||
            std::strcmp(enabled, "1") != 0) return result;
    unsigned count = 0;
    std::memcpy(&count, static_cast<const unsigned char*>(object) + 4, sizeof(count));
    if (count != 7) {
        std::fprintf(stderr, "HAL3 prime: unexpected buffer count=%u\n", count);
        return result;
    }
    flags[1] = 1;
    flags[2] = 1;
    std::fputs("HAL3 prime: marked indices 1 and 2 for initial QBUF\n", stderr);
    return result;
}



namespace {
template <typename Function>
Function vendor_function(const char* name) {
    void* address = vendor_dso ? dlsym(vendor_dso, name) : nullptr;
    if (!address) std::fprintf(stderr, "HAL3 correlation: missing %s\n", name);
    return reinterpret_cast<Function>(address);
}
}

extern "C" int _ZN7qcamera21QCamera3GrallocMemory15markFrameNumberEij(
        void* object, int index, unsigned frame) {
    using Fn = int (*)(void*, int, unsigned);
    const auto real = vendor_function<Fn>("_ZN7qcamera21QCamera3GrallocMemory15markFrameNumberEij");
    if (!real || real == &_ZN7qcamera21QCamera3GrallocMemory15markFrameNumberEij) return -ENOSYS;
    const int result = real(object, index, frame);
    std::fprintf(stderr, "HAL3 correlation: mark memory=%p index=%d frame=%u rc=%d\n",
                 object, index, frame, result);
    return result;
}

extern "C" int _ZN7qcamera21QCamera3GrallocMemory14getFrameNumberEi(void* object, int index) {
    using Fn = int (*)(void*, int);
    const auto real = vendor_function<Fn>("_ZN7qcamera21QCamera3GrallocMemory14getFrameNumberEi");
    if (!real || real == &_ZN7qcamera21QCamera3GrallocMemory14getFrameNumberEi) return -ENOSYS;
    const int frame = real(object, index);
    std::fprintf(stderr, "HAL3 correlation: get memory=%p index=%d frame=%d\n", object, index, frame);
    return frame;
}


extern "C" void _ZN7qcamera25QCamera3HardwareInterface20handleBufferWithLockEP21camera3_stream_bufferj(
        void* object, camera3_stream_buffer_t* buffer, unsigned frame) {
    using Fn = void (*)(void*, camera3_stream_buffer_t*, unsigned);
    const auto real = vendor_function<Fn>(
            "_ZN7qcamera25QCamera3HardwareInterface20handleBufferWithLockEP21camera3_stream_bufferj");
    if (!real || real == &_ZN7qcamera25QCamera3HardwareInterface20handleBufferWithLockEP21camera3_stream_bufferj)
        std::abort();
    static std::atomic<unsigned> buffer_trace_count{0};
    const unsigned trace = buffer_trace_count.fetch_add(1);

    camera3_stream_t* stream_v209 = nullptr;
    buffer_handle_t* handle_slot_v209 = nullptr;
    int status_v209 = -1;
    int acquire_v209 = -999;
    int release_v209 = -999;

    if (buffer) {
        stream_v209 = buffer->stream;
        handle_slot_v209 = buffer->buffer;
        status_v209 = static_cast<int>(buffer->status);
        acquire_v209 = buffer->acquire_fence;
        release_v209 = buffer->release_fence;
    }

    if (trace < 64) {
        const native_handle_t* handle_v209 =
                handle_slot_v209 ? *handle_slot_v209 : nullptr;
        ALOGI("hal3_buffer_fields_v209 enter frame=%u object=%p buffer=%p "
                "stream=%p handle_slot=%p handle=%p status=%d acquire=%d "
                "release=%d fmt=%#x size=%ux%u",
                frame, object, static_cast<void*>(buffer),
                static_cast<void*>(stream_v209),
                static_cast<void*>(handle_slot_v209),
                static_cast<const void*>(handle_v209),
                status_v209, acquire_v209, release_v209,
                stream_v209 ? stream_v209->format : -1,
                stream_v209 ? stream_v209->width : 0,
                stream_v209 ? stream_v209->height : 0);
    }

    real(object, buffer, frame);

    if (trace < 64) {
        ALOGI("hal3_buffer_fields_v209 exit frame=%u stream=%p "
                "handle_slot=%p status=%d acquire=%d release=%d",
                frame,
                buffer ? static_cast<void*>(buffer->stream) : nullptr,
                buffer ? static_cast<void*>(buffer->buffer) : nullptr,
                buffer ? static_cast<int>(buffer->status) : -1,
                buffer ? buffer->acquire_fence : -999,
                buffer ? buffer->release_fence : -999);
    }
}

namespace {
std::mutex metadata_observer_lifecycle;
// Held by metadata_observer_lifecycle through the synchronous vendor handler.
std::unique_ptr<unsigned char, decltype(&std::free)> rear_fhd_packet(nullptr, &std::free);
size_t rear_fhd_packet_capacity = 0;
bool metadata_observer_closing = false;
std::mutex fhd_submission_lock;
QuarkHal3SubmittedRequest fhd_submission{};

constexpr bool hd60_wait_for_requested_sof(bool matched_request, uint32_t scheduled_sof,
        uint32_t current_sof) {
    const auto remaining = static_cast<int32_t>(scheduled_sof - current_sof);
    return matched_request && remaining > 0 && remaining <= 8;
}

bool read_fhd_submission(QuarkHal3SubmittedRequest& submitted) {
    std::lock_guard<std::mutex> guard(fhd_submission_lock);
    if (!(fhd_submission.flags & QUARK_HAL3_SUBMITTED_REAR_VIDEO))
        return false;
    submitted = fhd_submission;
    return true;
}
}

extern "C" void quark_hal3_publish_fhd_submission(
        uint32_t frame, uint32_t flags, uint32_t first_frame) {
    std::lock_guard<std::mutex> guard(fhd_submission_lock);
    fhd_submission = {frame, flags, first_frame};
}

extern "C" void quark_hal3_prepare_camera_open() {
    std::lock_guard<std::mutex> guard(metadata_observer_lifecycle);
    quark_hal3_publish_fhd_submission(0, 0, 0);
    metadata_observer_closing = false;
    std::fputs("HAL3 metadata observer: ready for camera open\n", stderr);
}
extern "C" void quark_hal3_prepare_camera_close() {
    std::lock_guard<std::mutex> guard(metadata_observer_lifecycle);
    metadata_observer_closing = true;
    quark_hal3_publish_fhd_submission(0, 0, 0);
    rear_fhd_packet.reset();
    rear_fhd_packet_capacity = 0;
    std::fputs("HAL3 metadata observer: disabled before camera close\n", stderr);
}

extern "C" void _ZN7qcamera25QCamera3HardwareInterface22handleMetadataWithLockEP21mm_camera_super_buf_t(
        void* object, void* metadata) {
    using Fn = void (*)(void*, void*);
    const auto real = vendor_function<Fn>(
            "_ZN7qcamera25QCamera3HardwareInterface22handleMetadataWithLockEP21mm_camera_super_buf_t");
    if (!real || real == &_ZN7qcamera25QCamera3HardwareInterface22handleMetadataWithLockEP21mm_camera_super_buf_t)
        std::abort();
    static std::atomic<unsigned> metadata_trace_count{0};
    const unsigned handler_trace_sequence=metadata_trace_count.fetch_add(1);
    if(handler_trace_sequence<32)ALOGI("hal3_vendor_handler_v106 metadata enter object=%p packet=%p",object,metadata);
    std::unique_lock<std::mutex> lifecycle(metadata_observer_lifecycle);
    if (metadata_observer_closing) {
        lifecycle.unlock();
        real(object, metadata);
        if(handler_trace_sequence<32)ALOGI("hal3_vendor_handler_v106 metadata exit closing=1");
        return;
    }
    atrace_begin(ATRACE_TAG_CAMERA, "QuarkHAL3 prepare metadata");
    // Keep private packet/descriptor copies alive through the synchronous handler.
    // The original super-buffer node is consumed by the vendor handler.
    std::unique_ptr<unsigned char, decltype(&std::free)> packet_copy(nullptr, &std::free);
    std::unique_ptr<unsigned char, decltype(&std::free)> descriptor_copy(nullptr, &std::free);
    // Offsets read by XT1225's ARM32 handleMetadataWithLock itself.
    // This observer is enabled only in the isolated probe.
    const char* trace = std::getenv("QUARK_HAL3_TRACE_FRAME_META");
    if (trace != nullptr && std::strcmp(trace, "1") == 0 && metadata != nullptr) {
        static_assert(sizeof(void*) == 4, "XT1225 ARM32 blob only");
        const unsigned char* descriptor = nullptr;
        std::memcpy(&descriptor, static_cast<const unsigned char*>(metadata) + 0xc,
                    sizeof(descriptor));
        const unsigned char* payload = nullptr;
        if (descriptor != nullptr) {
            std::memcpy(&payload, descriptor + 0x200, sizeof(payload));
        }
        uint32_t observed_length = 0;
        if (descriptor != nullptr)
            std::memcpy(&observed_length, descriptor + 0x204, sizeof(observed_length));
        if (payload != nullptr && observed_length >= 0x13e0e4u &&
                observed_length <= 8u * 1024 * 1024) {
            // Observe the installed vendor tag chain before frame-number repair.
            // Slot values are at tag*0x36b8+8; links are at (tag+1)*0x36b8.
            const char* trace_tags = std::getenv("QUARK_HAL3_TRACE_METADATA_TAGS_TEST");
            static std::atomic<unsigned> raw_metadata_calls{0};
            if (trace_tags && std::strcmp(trace_tags, "1") == 0) {
                const unsigned sequence = raw_metadata_calls.fetch_add(1);
                if (sequence < 240 && (sequence < 4 || sequence % 15 == 0)) {
                    unsigned raw_tag = payload[0];
                    std::fprintf(stderr, "vendor_metadata_packet seq=%u length=%u head=%u\n",
                            sequence, observed_length, raw_tag);
                    for (unsigned visited = 0; raw_tag < 165 && visited < 165; ++visited) {
                        const size_t value_offset = static_cast<size_t>(raw_tag) * 0x36b8u + 8u;
                        const size_t next_offset = (static_cast<size_t>(raw_tag) + 1u) * 0x36b8u;
                        if (value_offset > observed_length || observed_length - value_offset < 8u ||
                                next_offset >= observed_length) break;
                        const unsigned next = payload[next_offset];
                        std::fprintf(stderr, "vendor_metadata_tag seq=%u tag=%u next=%u bytes=",
                                sequence, raw_tag, next);
                        for (unsigned byte = 0; byte < 8; ++byte)
                            std::fprintf(stderr, "%02x", payload[value_offset + byte]);
                        std::fputc('\n', stderr);
                        if (next <= raw_tag) break;
                        raw_tag = next;
                    }
                }
            }
            uint32_t valid = 0, frame = 0;
            uint32_t sensor_frame = 0;
            std::memcpy(&sensor_frame, descriptor + 0x14, sizeof(sensor_frame));
            if (const char* path = std::getenv("QUARK_HAL3_REQUEST_MAP_PATH")) {
                QuarkHal3SubmittedRequest submission{};
                const bool fhd_direct = read_fhd_submission(submission);
                bool have_submitted_frame_v215 = fhd_direct;
                if (fhd_direct) {
                    static std::atomic<bool> reported{false};
                    if (!reported.exchange(true, std::memory_order_relaxed))
                        ALOGI("quark_hal3_fhd_submission_in_memory active");
                } else {
                    const char* path = "/data/misc/media/quark-submitted-frame.bin";
                    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
                    if (fd >= 0) {
                        const ssize_t bytes = pread(fd, &submission, sizeof(submission), 0);
                        have_submitted_frame_v215 = bytes >=
                                static_cast<ssize_t>(sizeof(submission.frame));
                        close(fd);
                    }
                }
                uint32_t submitted_frame_v215 = submission.frame;

                const uint32_t backend_first_frame =
                        have_submitted_frame_v215 ? submission.backend_first_frame : 0;
                const auto belongs_to_backend = [&](uint32_t android_frame) {
                    return !backend_first_frame ||
                            static_cast<int32_t>(android_frame - backend_first_frame) >= 0;
                };

                bool found = false;
                uint32_t mapped_session = 0, mapped_frame = 0;
                unsigned metadata_map_retry_v204 = 0;
                uint32_t newest_mapped_sensor_v206 = 0;
                uint32_t newest_mapped_session_v210 = 0;
                uint32_t newest_mapped_android_v210 = 0;
                const bool rear_fhd_video = have_submitted_frame_v215 &&
                        (submission.flags & QUARK_HAL3_SUBMITTED_REAR_FHD_VIDEO) &&
                        !(submission.flags & QUARK_HAL3_SUBMITTED_STILL);
                static const bool short_video_wait = [] {
                    char value[PROP_VALUE_MAX] = {};
                    return __system_property_get("debug.quark.hal3.video_deadline", value) == 1 &&
                            value[0] == '1';
                }();
                const bool fast_video = short_video_wait && have_submitted_frame_v215 &&
                        (submission.flags & QUARK_HAL3_SUBMITTED_REAR_VIDEO) &&
                        !(submission.flags & QUARK_HAL3_SUBMITTED_STILL);
                const bool rear_hd60 = have_submitted_frame_v215 &&
                        (submission.flags & QUARK_HAL3_SUBMITTED_REAR_HD60) &&
                        !(submission.flags & QUARK_HAL3_SUBMITTED_STILL);
                const bool restrict_fullhd60_retries = rear_fhd_video &&
                        !rear_hd60 && (submission.flags & QUARK_HAL3_SUBMITTED_REAR_FHD60);
                const bool rear_fhd30_startup = rear_fhd_video && !rear_hd60 && !restrict_fullhd60_retries &&
                        !backend_first_frame && submitted_frame_v215 <= 4;
                uint32_t rear_fhd30_startup_session = 0;
                if (rear_hd60) {
                    static std::atomic<bool> reported_hd60{false};
                    if (!reported_hd60.exchange(true, std::memory_order_relaxed))
                        ALOGI("quark_hal3_hd60_metadata direct_reuse=1 attempts=2");
                }
                if (fast_video) {
                    static std::atomic<unsigned> reported_formats{0};
                    const unsigned format = submission.flags & QUARK_HAL3_SUBMITTED_REAR_VIDEO;
                    if (!(reported_formats.fetch_or(format, std::memory_order_relaxed) & format))
                        ALOGI("quark_hal3_video_metadata_short_wait mode=%s attempts=2",
                                rear_fhd_video ? "1080p" : "720p");
                }
                if (rear_fhd_video && !fast_video) {
                    static std::atomic<bool> reported{false};
                    if (!reported.exchange(true, std::memory_order_relaxed))
                        ALOGI("quark_hal3_rear_fhd_metadata_wait attempts=3");
                }
                // Do not stall the metadata callback for every sensor SOF
                // that has no corresponding Android capture request.
                // Allow the matching Android request to enter the vendor
                // queue before synthesizing metadata for the next sensor SOF.
                static std::mutex metadata_submitted_queue_mutex_v215;
                static bool metadata_submitted_queue_started_v215 = false;
                static uint32_t metadata_submitted_queue_session_v215 = 0;
                static uint32_t metadata_submitted_queue_emitted_v215 = 0;
                static uint32_t metadata_submitted_queue_sensor_v215 = 0;
                static uint32_t metadata_submitted_queue_first_frame = 0;

                bool fullhd60_queue_ready = false;
                if (restrict_fullhd60_retries) {
                    std::lock_guard<std::mutex> guard(metadata_submitted_queue_mutex_v215);
                    fullhd60_queue_ready = metadata_submitted_queue_started_v215 &&
                            metadata_submitted_queue_first_frame == backend_first_frame &&
                            static_cast<int32_t>(sensor_frame -
                                    metadata_submitted_queue_sensor_v215) >= 0;
                }
                const unsigned map_attempts = fullhd60_queue_ready ? 1u :
                        ((fast_video || rear_hd60) ? 2u : (rear_fhd_video ? 3u : 16u));
                if (fullhd60_queue_ready) {
                    static std::atomic<bool> reported{false};
                    if (!reported.exchange(true, std::memory_order_relaxed))
                        ALOGI("quark_hal3_fullhd60_metadata_no_retry active");
                }

                static unsigned hd60_metadata_waits = 0;
                const bool hd60_exact = rear_hd60;
                bool check_hd60_request = false;
                uint32_t hd60_session = 0, hd60_request = 0;
                uint32_t hd60_scheduled_sof = 0;
                bool hd60_have_scheduled_sof = false;
                if (rear_hd60 && hd60_exact) {
                    std::lock_guard<std::mutex> guard(metadata_submitted_queue_mutex_v215);
                    check_hd60_request = metadata_submitted_queue_started_v215 &&
                            metadata_submitted_queue_first_frame == backend_first_frame &&
                            static_cast<int32_t>(sensor_frame - metadata_submitted_queue_sensor_v215) >= 0;
                    hd60_session = metadata_submitted_queue_session_v215;
                    hd60_request = metadata_submitted_queue_emitted_v215 + 1;
                    check_hd60_request &= static_cast<int32_t>(submitted_frame_v215 - hd60_request) >= 0;
                }
                const auto observe_request = [&](const uint32_t* record) {
                    if (rear_fhd30_startup && record[3] == 0 && record[2] <= 1)
                        rear_fhd30_startup_session = record[1];
                    if (check_hd60_request && record[1] == hd60_session && record[3] == hd60_request) {
                        hd60_scheduled_sof = record[2];
                        hd60_have_scheduled_sof = true;
                    }
                };
                for (; metadata_map_retry_v204 < map_attempts && !found &&
                        newest_mapped_sensor_v206 < sensor_frame;
                        ++metadata_map_retry_v204) {
                    if (metadata_map_retry_v204)
                        usleep(1000);

                    const int fd = open(path,
                            O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
                    if (fd < 0)
                        continue;

                    const char* batch =
                            std::getenv("QUARK_HAL3_BATCH_MAP_READ_TEST");
                    if (batch && std::strcmp(batch, "1") == 0) {
                        uint32_t records[1024][4];
                        ssize_t bytes = -1;
                        bool recent_covers_request = false;
                        if (rear_hd60 && hd60_exact) {
                            constexpr size_t recent_capacity = 64 * sizeof(records[0]);
                            bytes = pread(fd, records, recent_capacity,
                                          request_map_tail_offset(fd, sizeof(records[0]), recent_capacity));
                            if (bytes >= static_cast<ssize_t>(sizeof(records[0])) &&
                                    bytes % static_cast<ssize_t>(sizeof(records[0])) == 0) {
                                const auto* oldest = records[0];
                                const bool covers_sof = oldest[2] <= sensor_frame;
                                const bool covers_pending = !check_hd60_request ||
                                        (oldest[1] == hd60_session && oldest[3] <= hd60_request);
                                recent_covers_request = oldest[0] == 0x51484d31u &&
                                        belongs_to_backend(oldest[3]) && covers_sof && covers_pending;
                                if (recent_covers_request) {
                                    static std::atomic<bool> reported{false};
                                    if (!reported.exchange(true, std::memory_order_relaxed))
                                        ALOGI("quark_hd60_request_map recent_records=64");
                                }
                            }
                        }
                        // An earlier SOF or pending request may be outside the short window.
                        if (!recent_covers_request) {
                            bytes = pread(fd, records, sizeof(records),
                                          request_map_tail_offset(fd, sizeof(records[0]), sizeof(records)));
                        }
                        const size_t count = bytes > 0 ?
                                static_cast<size_t>(bytes) /
                                        sizeof(records[0]) : 0;
                        for (size_t i = 0; i < count; ++i) {
                            const auto* record = records[i];
                            if (record[0] != 0x51484d31u ||
                                    !belongs_to_backend(record[3]))
                                continue;
                            observe_request(record);
                            if (!newest_mapped_session_v210 ||
                                    record[2] > newest_mapped_sensor_v206) {
                                newest_mapped_sensor_v206 = record[2];
                                newest_mapped_session_v210 = record[1];
                                newest_mapped_android_v210 = record[3];
                            }
                            if (record[2] == sensor_frame) {
                                found = true;
                                mapped_session = record[1];
                                mapped_frame = record[3];
                            }
                        }
                    } else {
                        uint32_t record[4];
                        off_t offset = request_map_tail_offset(fd, sizeof(record), 1024 * sizeof(record));
                        for (unsigned i = 0; i < 1024 &&
                                pread(fd, record, sizeof(record), offset) ==
                                        static_cast<ssize_t>(sizeof(record));
                                ++i, offset += sizeof(record)) {
                            if (record[0] != 0x51484d31u ||
                                    !belongs_to_backend(record[3]))
                                continue;
                            observe_request(record);
                            if (!newest_mapped_session_v210 ||
                                    record[2] > newest_mapped_sensor_v206) {
                                newest_mapped_sensor_v206 = record[2];
                                newest_mapped_session_v210 = record[1];
                                newest_mapped_android_v210 = record[3];
                            }
                            if (record[2] == sensor_frame) {
                                found = true;
                                mapped_session = record[1];
                                mapped_frame = record[3];
                            }
                        }
                    }
                    close(fd);
                }
                bool exact_metadata = found;
                if (!found && newest_mapped_sensor_v206 != 0 &&
                        newest_mapped_session_v210 != 0 &&
                        static_cast<int32_t>(
                                sensor_frame - newest_mapped_sensor_v206) > 0) {
                    const uint32_t delta_v212 =
                            sensor_frame - newest_mapped_sensor_v206;
                    mapped_session = newest_mapped_session_v210;
                    mapped_frame =
                            newest_mapped_android_v210 + delta_v212;
                    found = true;
                    ALOGI("metadata_map_extrapolate_v212 "
                            "sensor=%u newest=%u base_android=%u "
                            "mapped_android=%u session=%u",
                            sensor_frame, newest_mapped_sensor_v206,
                            newest_mapped_android_v210, mapped_frame,
                            mapped_session);
                }

                if (have_submitted_frame_v215 &&
                        (submission.flags & QUARK_HAL3_SUBMITTED_STILL)) {
                    exact_metadata = exact_metadata && mapped_frame == submission.frame;
                    for (unsigned waits = 0; !exact_metadata && waits < 16; ++waits) {
                        usleep(1000);
                        const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
                        if (fd < 0) continue;
                        uint32_t records[1024][4];
                        const ssize_t bytes = pread(fd, records, sizeof(records),
                                      request_map_tail_offset(fd, sizeof(records[0]), sizeof(records)));
                        close(fd);
                        if (bytes <= 0) continue;
                        for (size_t i = 0; i < static_cast<size_t>(bytes) / sizeof(records[0]); ++i) {
                            // Allow the still's confirmed SOF to arrive one
                            // metadata callback late. Keep the exact Android
                            // request and the active QCamera session.
                            if (records[i][0] == 0x51484d31u &&
                                    sensor_frame - records[i][2] <= 1u &&
                                    records[i][3] == submission.frame &&
                                    (!newest_mapped_session_v210 ||
                                     records[i][1] == newest_mapped_session_v210)) {
                                mapped_session = records[i][1];
                                mapped_frame = records[i][3];
                                found = exact_metadata = true;
                                break;
                            }
                        }
                    }
                    if (!exact_metadata) {
                        // Preserve the still request for its real sensor frame.
                        if (submitted_frame_v215) --submitted_frame_v215;
                        else have_submitted_frame_v215 = false;
                    } else {
                        ALOGI("quark_hal3_still_metadata_exact window=16");
                    }
                }

                {
                    std::lock_guard<std::mutex> queue_guard_v215(
                            metadata_submitted_queue_mutex_v215);

                    const bool sensor_restarted_v215 =
                            metadata_submitted_queue_started_v215 &&
                            static_cast<int32_t>(
                                    sensor_frame -
                                    metadata_submitted_queue_sensor_v215) < 0;

                    const uint32_t available_session_v215 =
                            mapped_session != 0 ?
                                    mapped_session :
                                    newest_mapped_session_v210;

                    if (metadata_submitted_queue_first_frame != backend_first_frame ||
                            sensor_restarted_v215 ||
                            (metadata_submitted_queue_started_v215 &&
                             available_session_v215 != 0 &&
                             available_session_v215 !=
                                     metadata_submitted_queue_session_v215)) {
                        metadata_submitted_queue_started_v215 = false;
                        hd60_metadata_waits = 0;
                    }

                    metadata_submitted_queue_first_frame = backend_first_frame;
                    if (!metadata_submitted_queue_started_v215) {
                        // A new FHD30 session can see metadata one SOF after each
                        // mapped request. If every extrapolation points past the
                        // last submission, seed from the latest confirmed map entry
                        // in the epoch that began at Android frame zero.
                        const bool seed_rear_fhd30 = rear_fhd30_startup &&
                                rear_fhd30_startup_session != 0 &&
                                rear_fhd30_startup_session == newest_mapped_session_v210 &&
                                newest_mapped_sensor_v206 != 0 && newest_mapped_android_v210 != 0;
                        // Keep the same bounded reseeding for later configurations.
                        if ((backend_first_frame || seed_rear_fhd30) && have_submitted_frame_v215 &&
                                !(submission.flags & QUARK_HAL3_SUBMITTED_STILL) &&
                                newest_mapped_session_v210 &&
                                static_cast<int32_t>(sensor_frame - newest_mapped_sensor_v206) >= 0 &&
                                sensor_frame - newest_mapped_sensor_v206 <= 4 &&
                                static_cast<int32_t>(
                                        submitted_frame_v215 - newest_mapped_android_v210) >= 0 &&
                                (!found || static_cast<int32_t>(
                                        submitted_frame_v215 - mapped_frame) < 0)) {
                            mapped_session = newest_mapped_session_v210;
                            mapped_frame = newest_mapped_android_v210;
                            found = true;
                            if (seed_rear_fhd30) {
                                ALOGI("quark_hal3_fhd30_cold_metadata_seed sensor=%u sof=%u frame=%u",
                                        sensor_frame, newest_mapped_sensor_v206, mapped_frame);
                            } else {
                                ALOGI("quark_hal3_switch_metadata first=%u sensor=%u mapped=%u",
                                        backend_first_frame, sensor_frame, mapped_frame);
                            }
                        }
                        if (found && have_submitted_frame_v215 &&
                                static_cast<int32_t>(
                                        submitted_frame_v215 -
                                        mapped_frame) >= 0) {
                            metadata_submitted_queue_started_v215 = true;
                            metadata_submitted_queue_session_v215 =
                                    available_session_v215;
                            metadata_submitted_queue_emitted_v215 =
                                    mapped_frame;
                        } else {
                            found = false;
                            mapped_session = 0;
                            mapped_frame = 0;
                        }
                    } else if (check_hd60_request &&
                            hd60_session == metadata_submitted_queue_session_v215 &&
                            hd60_request == metadata_submitted_queue_emitted_v215 + 1 &&
                            hd60_metadata_waits < 8 &&
                            hd60_wait_for_requested_sof(hd60_have_scheduled_sof,
                                    hd60_scheduled_sof, sensor_frame)) {
                        // This callback precedes the recorded SOF of the pending
                        // request. Leave its credit and metadata pending.
                        found = false;
                        mapped_session = 0;
                        mapped_frame = 0;
                        ++hd60_metadata_waits;
                        static std::atomic<unsigned> waits{0};
                        if (waits.fetch_add(1, std::memory_order_relaxed) < 16)
                            ALOGI("quark_hal3_hd60_metadata_wait_exact sensor=%u target=%u request=%u",
                                    sensor_frame, hd60_scheduled_sof, hd60_request);
                    } else if (have_submitted_frame_v215 &&
                            static_cast<int32_t>(
                                    submitted_frame_v215 -
                                    metadata_submitted_queue_emitted_v215) > 0) {
                        mapped_session =
                                metadata_submitted_queue_session_v215;
                        mapped_frame =
                                metadata_submitted_queue_emitted_v215 + 1;
                        metadata_submitted_queue_emitted_v215 =
                                mapped_frame;
                        hd60_metadata_waits = 0;
                        found = true;
                    } else {
                        found = false;
                        mapped_session = 0;
                        mapped_frame = 0;
                    }

                    metadata_submitted_queue_sensor_v215 = sensor_frame;

                    ALOGI("metadata_submitted_queue_v215 sensor=%u "
                            "submitted=%u have_submitted=%d mapped=%d "
                            "session=%u android=%u",
                            sensor_frame, submitted_frame_v215,
                            have_submitted_frame_v215, found,
                            mapped_session, mapped_frame);
                }

                ALOGI("metadata_map_wait_v213 sensor=%u found=%d attempts=%u newest=%u",
                        sensor_frame, found, metadata_map_retry_v204,
                        newest_mapped_sensor_v206);
                ALOGI("hal3_metadata_correlation_v109 sensor_frame=%u mapped=%d session=%u android_frame=%u", sensor_frame, found, mapped_session, mapped_frame);
                const char* repair = std::getenv("QUARK_HAL3_METADATA_MAP_TEST");
                if (found && repair && std::strcmp(repair, "1") == 0) {
                    uint32_t packet_length = 0;
                    std::memcpy(&packet_length, descriptor + 0x204, sizeof(packet_length));
                    constexpr unsigned packet_stride = 0x36b8;
                    if (packet_length >= 94u * packet_stride + 1 && packet_length <= 8u * 1024 * 1024) {
                        unsigned char* packet_storage = nullptr;
                        if (rear_fhd_video || rear_hd60) {
                            if (rear_fhd_packet_capacity < packet_length) {
                                auto* replacement = static_cast<unsigned char*>(
                                        std::malloc(packet_length));
                                if (replacement) {
                                    rear_fhd_packet.reset(replacement);
                                    rear_fhd_packet_capacity = packet_length;
                                }
                            }
                            if (rear_fhd_packet_capacity >= packet_length)
                                packet_storage = rear_fhd_packet.get();
                        }
                        if (!packet_storage) {
                            packet_copy.reset(static_cast<unsigned char*>(std::malloc(packet_length)));
                            packet_storage = packet_copy.get();
                        }
                        descriptor_copy.reset(static_cast<unsigned char*>(std::malloc(0x20c)));
                        if (packet_storage && descriptor_copy) {
                            std::memcpy(packet_storage, payload, packet_length);
                            auto* data = packet_storage;
                            unsigned char* insertion_link = data;
                            unsigned current = *insertion_link;
                            bool saw_valid = false, chain_ok = true;
                            for (unsigned steps = 0; current < 93 && steps < 94; ++steps) {
                                saw_valid |= current == 85;
                                auto* next_link = data + (current + 1) * packet_stride;
                                const unsigned next = *next_link;
                                if (next <= current || next > 165) { chain_ok = false; break; }
                                insertion_link = next_link;
                                current = next;
                            }
                            if (chain_ok && saw_valid && current >= 93 && current <= 165) {
                                if (current != 93) {
                                    data[94u * packet_stride] = static_cast<unsigned char>(current);
                                    *insertion_link = 93;
                                }
                                const uint32_t valid_frame = 1;
                                std::memcpy(data + 0x122b20, &valid_frame, sizeof(valid_frame));
                                std::memcpy(data + 0x13e0e0, &mapped_frame, sizeof(mapped_frame));
                                std::memcpy(descriptor_copy.get(), descriptor, 0x20c);
                                const unsigned char* copied_payload = packet_storage;
                                std::memcpy(descriptor_copy.get() + 0x200, &copied_payload, sizeof(copied_payload));
                                const unsigned char* copied_descriptor = descriptor_copy.get();
                                std::memcpy(static_cast<unsigned char*>(metadata) + 0xc,
                                            &copied_descriptor, sizeof(copied_descriptor));
                                descriptor = copied_descriptor;
                                payload = copied_payload;
                                ALOGI("hal3_private_metadata_mapping_v109 sensor=%u android=%u bytes=%u", sensor_frame, mapped_frame, packet_length);
                            } else {
                                ALOGI("hal3_private_metadata_mapping_skipped_v109 reason=unexpected_tag_chain");
                            }
                        }
                    } else {
                        ALOGI("hal3_private_metadata_mapping_skipped_v109 length=%u", packet_length);
                    }
                }
            }
            std::memcpy(&valid, payload + 0x122b20, sizeof(valid));
            std::memcpy(&frame, payload + 0x13e0e0, sizeof(frame));
            ALOGI("hal3_sensor_frame_v110 sensor_frame=%u metadata_valid=%u metadata_frame=%u", sensor_frame, valid, frame);
            constexpr unsigned stride = 0x36b8;
            unsigned tag = payload[0];
            bool has_valid_tag = false, has_frame_tag = false;
            for (unsigned visited = 0; tag <= 93 && visited < 94; ++visited) {
                has_valid_tag |= tag == 85;
                has_frame_tag |= tag == 93;
                const unsigned next = payload[(tag + 1) * stride];
                if (next <= tag) break;
                tag = next;
            }
            ALOGI("hal3_frame_metadata_v109 valid=%u frame=%u head=%u tag85=%d tag93=%d",
                         valid, frame, static_cast<unsigned>(payload[0]),
                         has_valid_tag, has_frame_tag);
        } else {
            ALOGI("hal3_frame_metadata_v109 payload=unavailable");
        }
    }
    atrace_end(ATRACE_TAG_CAMERA);
    atrace_begin(ATRACE_TAG_CAMERA, "QuarkHAL3 native metadata");
    real(object, metadata);
    atrace_end(ATRACE_TAG_CAMERA);
    if(handler_trace_sequence<32)ALOGI("hal3_vendor_handler_v106 metadata exit closing=0");
}

// ARM32 cam_dimension_t is two 32-bit integers passed by value.
struct QuarkEncoderDimension { int32_t width; int32_t height; };
extern "C" int _ZN7qcamera15QCamera3Channel9addStreamE17cam_stream_type_t12cam_format_t15cam_dimension_th(
        void* object, int stream_type, int format, QuarkEncoderDimension dimensions,
        unsigned char buffers) {
    using Fn = int (*)(void*, int, int, QuarkEncoderDimension, unsigned char);
    const auto real = vendor_function<Fn>(
            "_ZN7qcamera15QCamera3Channel9addStreamE17cam_stream_type_t12cam_format_t15cam_dimension_th");
    if (!real || real == &_ZN7qcamera15QCamera3Channel9addStreamE17cam_stream_type_t12cam_format_t15cam_dimension_th)
        return -ENOSYS;
    const char* nv21 = std::getenv("QUARK_HAL3_NV21_VIDEO_TEST");
    if (nv21 && std::strcmp(nv21, "1") == 0 && stream_type == 4 && format == 1) {
        format = 2; // CAM_FORMAT_YUV_420_NV21, matching the NV21 gralloc allocation.
        std::fprintf(stderr, "HAL3 NV21 stream: format=2 width=%d height=%d buffers=%u\n",
                dimensions.width, dimensions.height, static_cast<unsigned>(buffers));
    }
    const char* venus = std::getenv("QUARK_HAL3_VENUS_VIDEO_TEST");
    if (venus && std::strcmp(venus, "1") == 0 && stream_type == 4 && format == 1) {
        // Match the actual Venus allocation: CAM_FORMAT_YUV_420_NV12_VENUS=7.
        // This selects the correct plane padding in the camera pipeline itself.
        format = 7;
        std::fprintf(stderr, "HAL3 Venus stream: format=7 width=%d height=%d buffers=%u\n",
                dimensions.width, dimensions.height, static_cast<unsigned>(buffers));
    }
    const char* snapshot_pool = std::getenv("QUARK_HAL3_SNAPSHOT_PRIME_TEST");
    if (snapshot_pool && std::strcmp(snapshot_pool, "1") == 0 && stream_type == 3 && buffers == 1) {
        buffers = 3;
        std::fputs("HAL3 snapshot pool: stream buffers 1 -> 3\n", stderr);
    }
    return real(object, stream_type, format, dimensions, buffers);
}

// Installed ARM32 frame-offset record: 0x108 bytes, eight 32-byte planes.
extern "C" int _ZN7qcamera14QCamera3Stream14getFrameOffsetER22cam_frame_len_offset_t(
        void* object, void* output) {
    using Fn = int (*)(void*, void*);
    const auto real = vendor_function<Fn>(
            "_ZN7qcamera14QCamera3Stream14getFrameOffsetER22cam_frame_len_offset_t");
    if (!real || real == &_ZN7qcamera14QCamera3Stream14getFrameOffsetER22cam_frame_len_offset_t)
        return -ENOSYS;
    const int rc = real(object, output);
    if (rc == 0 && output && std::getenv("QUARK_HAL3_VENUS_VIDEO_TEST")) {
        uint32_t layout[66]{};
        std::memcpy(layout, output, sizeof(layout));
        std::fprintf(stderr, "HAL3 plane layout: stream=%p planes=%u frame_bytes=%u\n",
                object, layout[0], layout[65]);
        if (layout[0] <= 8) {
            for (unsigned i = 0; i < layout[0]; ++i) {
                const unsigned base = 1 + i * 8;
                std::fprintf(stderr,
                        "HAL3 plane layout: plane=%u bytes=%u offset=%u x=%u y=%u stride=%u scanline=%u width=%u height=%u\n",
                        i, layout[base], layout[base+1], layout[base+2], layout[base+3],
                        layout[base+4], layout[base+5], layout[base+6], layout[base+7]);
            }
        }
    }
    return rc;
}

static void quark_trace_effective_planes(const char* stage, const void* output) {
    if (!output || !std::getenv("QUARK_HAL3_VENUS_VIDEO_TEST")) return;
    uint32_t layout[66]{};
    std::memcpy(layout, output, sizeof(layout));
    std::fprintf(stderr, "HAL3 effective planes: stage=%s planes=%u frame_bytes=%u\n",
            stage, layout[0], layout[65]);
    if (layout[0] <= 8) {
        for (unsigned i = 0; i < layout[0]; ++i) {
            const unsigned base = 1 + i * 8;
            std::fprintf(stderr,
                    "HAL3 effective planes: plane=%u bytes=%u offset=%u x=%u y=%u stride=%u scanline=%u width=%u height=%u\n",
                    i, layout[base], layout[base+1], layout[base+2], layout[base+3],
                    layout[base+4], layout[base+5], layout[base+6], layout[base+7]);
        }
    }
}
namespace {
thread_local bool snapshot_heap_seen = false;
thread_local bool snapshot_heap_allocating = false;
bool snapshot_prime_enabled() {
    const char* value = std::getenv("QUARK_HAL3_SNAPSHOT_PRIME_TEST");
    return value && std::strcmp(value, "1") == 0;
}
}
extern "C" int _ZN7qcamera18QCamera3HeapMemory8allocateEiib(void* object, int count, int size, bool queue_all) {
    using Fn = int (*)(void*, int, int, bool);
    const auto real = vendor_function<Fn>("_ZN7qcamera18QCamera3HeapMemory8allocateEiib");
    if (!real) return -ENOSYS;
    if (snapshot_heap_allocating && snapshot_prime_enabled() && count == 1) {
        count = 3;
        std::fputs("HAL3 snapshot pool: heap buffers 1 -> 3\n", stderr);
    }
    return real(object, count, size, queue_all);
}
extern "C" void* _ZN7qcamera18QCamera3PicChannel13getStreamBufsEj(void* object, unsigned length) {
    using Fn = void* (*)(void*, unsigned);
    const auto real = vendor_function<Fn>("_ZN7qcamera18QCamera3PicChannel13getStreamBufsEj");
    if (!real) return nullptr;
    const bool previous = snapshot_heap_allocating;
    snapshot_heap_allocating = snapshot_prime_enabled();
    void* memory = real(object, length);
    snapshot_heap_allocating = previous;
    if (memory && snapshot_prime_enabled()) snapshot_heap_seen = true;
    return memory;
}
extern "C" int _ZN7qcamera14QCamera3Stream7getBufsEP22cam_frame_len_offset_tPhPS3_PP19mm_camera_buf_def_tP29mm_camera_map_unmap_ops_tbl_t(
        void* object, void* layout, void* count, void* flags, void* buffers, void* operations) {
    using Fn = int (*)(void*, void*, void*, void*, void*, void*);
    const auto real = vendor_function<Fn>(
            "_ZN7qcamera14QCamera3Stream7getBufsEP22cam_frame_len_offset_tPhPS3_PP19mm_camera_buf_def_tP29mm_camera_map_unmap_ops_tbl_t");
    if (!real || real == &_ZN7qcamera14QCamera3Stream7getBufsEP22cam_frame_len_offset_tPhPS3_PP19mm_camera_buf_def_tP29mm_camera_map_unmap_ops_tbl_t)
        return -ENOSYS;
    quark_trace_effective_planes("getBufs", layout);
    const bool previous_snapshot_seen = snapshot_heap_seen;
    snapshot_heap_seen = false;
    const int result = real(object, layout, count, flags, buffers, operations);
    const bool snapshot = snapshot_heap_seen;
    snapshot_heap_seen = previous_snapshot_seen;
    if (result == 0 && snapshot_prime_enabled() && snapshot && count && flags) {
        const auto number = *static_cast<unsigned char*>(count);
        auto* registration = *static_cast<unsigned char**>(flags);
        if (number == 3 && registration && registration[0] == 0 &&
                registration[1] == 0 && registration[2] == 0) {
            registration[1] = registration[2] = 1;
            std::fputs("HAL3 snapshot prime: queue buffers 1 and 2, reserve buffer 0 for request\n", stderr);
        } else {
            std::fprintf(stderr, "HAL3 snapshot prime: skipped unexpected count=%u or flags\n", number);
        }
    }
    return result;
}
extern "C" int _ZN7qcamera14QCamera3Stream8get_bufsEP22cam_frame_len_offset_tPhPS3_PP19mm_camera_buf_def_tP29mm_camera_map_unmap_ops_tbl_tPv(
        void* layout, void* count, void* flags, void* buffers, void* operations, void* user) {
    using Fn = int (*)(void*, void*, void*, void*, void*, void*);
    const auto real = vendor_function<Fn>(
            "_ZN7qcamera14QCamera3Stream8get_bufsEP22cam_frame_len_offset_tPhPS3_PP19mm_camera_buf_def_tP29mm_camera_map_unmap_ops_tbl_tPv");
    if (!real || real == &_ZN7qcamera14QCamera3Stream8get_bufsEP22cam_frame_len_offset_tPhPS3_PP19mm_camera_buf_def_tP29mm_camera_map_unmap_ops_tbl_tPv)
        return -ENOSYS;
    quark_trace_effective_planes("get_bufs_callback", layout);
    return real(layout, count, flags, buffers, operations, user);
}

extern "C" int _ZN7qcamera25QCamera3HardwareInterface22AddSetParmEntryToBatchEP13parm_buffer_t20cam_intf_parm_type_tjPv(
        void* object, void* batch, int tag, unsigned size, void* value) {
    using Fn = int (*)(void*, void*, int, unsigned, void*);
    const auto real = vendor_function<Fn>(
            "_ZN7qcamera25QCamera3HardwareInterface22AddSetParmEntryToBatchEP13parm_buffer_t20cam_intf_parm_type_tjPv");
    if (!real || real == &_ZN7qcamera25QCamera3HardwareInterface22AddSetParmEntryToBatchEP13parm_buffer_t20cam_intf_parm_type_tjPv)
        return -ENOSYS;
    // Diagnostic only: retain the HAL3 client but compare the daemon's HAL1 path.
    // AddSetParmEntryToBatch copies the scalar synchronously into the batch.
    uint32_t daemon_hal_version = 1;
    const char* daemon_hal1_test = std::getenv("QUARK_HAL3_DAEMON_HAL1_TEST");
    uint32_t requested_hal_version = 0;
    if (tag == 0 && size == sizeof(requested_hal_version) && value != nullptr) {
        std::memcpy(&requested_hal_version, value, sizeof(requested_hal_version));
        if (daemon_hal1_test != nullptr && std::strcmp(daemon_hal1_test, "1") == 0
                && requested_hal_version == 3) {
            value = &daemon_hal_version;
            std::fputs("HAL3 diagnostic: daemon HAL_VERSION override 3 -> 1\n", stderr);
        }
    }
    // Opt-in repair of the installed HAL's zeroed video FPS fields.
    // CAM_INTF_PARM_FPS_RANGE is tag 8, four floats in the installed ARM32 ABI.
    float repaired_fps[4]{};
    const char* repair_video_fps = std::getenv("QUARK_HAL3_REPAIR_VIDEO_FPS_TEST");
    if (repair_video_fps && std::strcmp(repair_video_fps, "1") == 0 &&
            tag == 8 && size == sizeof(repaired_fps) && value) {
        std::memcpy(repaired_fps, value, sizeof(repaired_fps));
        if (repaired_fps[0] >= 1.0f && repaired_fps[0] <= 60.0f &&
                repaired_fps[1] >= repaired_fps[0] && repaired_fps[1] <= 60.0f &&
                repaired_fps[2] == 0.0f && repaired_fps[3] == 0.0f) {
            repaired_fps[2] = repaired_fps[0];
            repaired_fps[3] = repaired_fps[1];
            value = repaired_fps;
            std::fprintf(stderr, "HAL3 fps repair: video range %.3f,%.3f\n",
                    static_cast<double>(repaired_fps[2]), static_cast<double>(repaired_fps[3]));
        }
    }
    const int result = real(object, batch, tag, size, value);
    const char* trace_3a = std::getenv("QUARK_HAL3_TRACE_3A_TEST");
    if (trace_3a && std::strcmp(trace_3a, "1") == 0 && value && size > 0 && size <= 16 &&
            ((tag >= 1 && tag <= 13) || (tag == 100 && size == 8))) {
        std::fprintf(stderr, "camera_3a_command tag=%d bytes=%u rc=%d payload=", tag, size, result);
        const auto* bytes = static_cast<const unsigned char*>(value);
        for (unsigned i = 0; i < size; ++i) std::fprintf(stderr, "%02x", bytes[i]);
        std::fputc('\n', stderr);
    }
    const char* trace = std::getenv("QUARK_HAL3_TRACE_FRAME_META");
    if (trace != nullptr && std::strcmp(trace, "1") == 0) {
        uint32_t scalar = 0;
        if (size == sizeof(scalar) && value != nullptr) std::memcpy(&scalar, value, sizeof(scalar));
        if (tag == 94 && size == 100 && value != nullptr) {
            // Preserve the complete installed packet without assuming Shamu's layout.
            uint32_t info[25]{};
            std::memcpy(info, value, sizeof(info));
            for (unsigned i = 0; i < 25; ++i)
                std::fprintf(stderr, "HAL3 stream packet: offset=%u word=%#x decimal=%u\n",
                        i * 4, info[i], info[i]);
        }
        if (tag == 8 && size == 16 && value != nullptr) {
            float fps_values[4]{};
            uint32_t fps_words[4]{};
            std::memcpy(fps_values, value, sizeof(fps_values));
            std::memcpy(fps_words, value, sizeof(fps_words));
            std::fprintf(stderr,
                    "HAL3 fps payload: values=%.6f,%.6f,%.6f,%.6f words=%08x,%08x,%08x,%08x\n",
                    static_cast<double>(fps_values[0]), static_cast<double>(fps_values[1]),
                    static_cast<double>(fps_values[2]), static_cast<double>(fps_values[3]),
                    fps_words[0], fps_words[1], fps_words[2], fps_words[3]);
        }
        if (tag == 145 && size == 36 && value != nullptr) {
            uint32_t words[9]{};
            std::memcpy(words, value, sizeof(words));
            std::fprintf(stderr, "HAL3 stream selection: %u %u %u %u %u %u %u %u %u\n",
                         words[0], words[1], words[2], words[3], words[4],
                         words[5], words[6], words[7], words[8]);
        }
        std::fprintf(stderr, "HAL3 request batch: tag=%d size=%u scalar=%u rc=%d\n",
                     tag, size, scalar, result);
    }
    return result;
}

namespace {
std::atomic<bool> jpeg_matrix_contract_ready{false};
std::atomic<uint32_t> jpeg_matrix_source_fd{0}, jpeg_matrix_source_capacity{0};
std::atomic<uint32_t> jpeg_matrix_y_bytes{0}, jpeg_matrix_uv_bytes{0};
}
// Inspect the legacy session descriptor before JPEG configuration.
extern "C" int mm_jpeg_create_session(void* object, uint32_t client, void* parameters, uint32_t* session) {
    using Fn = int (*)(void*, uint32_t, void*, uint32_t*);
    static Fn real = []() -> Fn {
        void* library = dlopen("libmmjpeg_interface.so", RTLD_NOW | RTLD_NOLOAD);
        return library ? reinterpret_cast<Fn>(dlsym(library, "mm_jpeg_create_session")) : nullptr;
    }();
    if (!real) return -ENOSYS;
    const char* enabled = std::getenv("QUARK_HAL3_JPEG_DRY_RUN_TEST");
    if (enabled && std::strcmp(enabled, "1") == 0 && parameters) {
        // The session starts with counts and fixed buffer descriptors. No pointed data is read.
        uint32_t words[64]{};
        std::memcpy(words, parameters, sizeof(words));
        std::fprintf(stderr, "jpeg_dry_run session client=%u prefix_bytes=%zu\n", client, sizeof(words));
        for (unsigned i = 0; i < 64; ++i)
            std::fprintf(stderr, "jpeg_dry_run session_word offset=%u value=%#x decimal=%u\n", i*4, words[i], words[i]);
        std::fflush(stderr);
    }
    const char* contract_mode = std::getenv("QUARK_HAL3_JPEG_MATRIX_TEST");
    if (contract_mode && std::strcmp(contract_mode, "1") == 0 && parameters) {
        uint32_t header[19]{};
        std::memcpy(header, parameters, sizeof(header));
        const bool valid = header[0] > 0 && header[0] <= 24 && header[2] > 0 &&
                header[9] == 2 && header[6] > 0 && header[6] < 0x80000000u &&
                header[7] > 0 && header[7] <= 64u * 1024u * 1024u &&
                header[10] > 0 && header[18] > 0 &&
                static_cast<uint64_t>(header[10]) + header[18] <= header[7];
        jpeg_matrix_source_fd.store(header[6]);
        jpeg_matrix_source_capacity.store(header[7]);
        jpeg_matrix_y_bytes.store(header[10]);
        jpeg_matrix_uv_bytes.store(header[18]);
        jpeg_matrix_contract_ready.store(valid);
        std::fprintf(stderr, "jpeg_matrix contract_valid=%d fd=%u capacity=%u y=%u uv=%u\n",
                valid, header[6], header[7], header[10], header[18]);
    }
    const int result = real(object, client, parameters, session);
    const char* session_only = std::getenv("QUARK_HAL3_JPEG_SESSION_ONLY_TEST");
    const char* matrix = std::getenv("QUARK_HAL3_JPEG_MATRIX_TEST");
    if (result == 0 && session_only && std::strcmp(session_only, "1") == 0 &&
            matrix && std::strcmp(matrix, "1") == 0) {
        std::fprintf(stderr, "jpeg_matrix session_created=%u dry_cancel_before_start_job=1\n",
                session ? *session : 0u);
        std::fflush(stderr);
        return -ECANCELED;
    }
    return result;
}

namespace { std::atomic<bool> jpeg_test_input_validated{false}; }

// Isolated JPEG dry run: inspect mapped buffer descriptors, block DMA start.
extern "C" int ioctl(int fd, int request, ...) {
    va_list args;
    va_start(args, request);
    void* argument = va_arg(args, void*);
    va_end(args);
    using Fn = int (*)(int, int, ...);
    static Fn real = []() -> Fn {
        void* handle = dlopen("libc.so", RTLD_NOW | RTLD_NOLOAD);
        return handle ? reinterpret_cast<Fn>(dlsym(handle, "ioctl")) : nullptr;
    }();
    if (!real) { errno = ENOSYS; return -1; }
    const char* enabled = std::getenv("QUARK_HAL3_JPEG_DRY_RUN_TEST");
    if (enabled && std::strcmp(enabled, "1") == 0 &&
            (static_cast<uint32_t>(request) == 0x40106704u ||
             static_cast<uint32_t>(request) == 0x40306705u ||
             static_cast<uint32_t>(request) == 0x40306708u)) {
        char descriptor[64], path[256];
        std::snprintf(descriptor, sizeof(descriptor), "/proc/self/fd/%d", fd);
        const ssize_t length = readlink(descriptor, path, sizeof(path) - 1);
        if (length > 0) {
            path[length] = 0;
            if (std::strncmp(path, "/dev/jpeg", 9) == 0) {
                if (static_cast<uint32_t>(request) == 0x40106704u) {
                    const char* hardware = std::getenv("QUARK_HAL3_JPEG_HARDWARE_TEST");
                    const char* dimensions = std::getenv("QUARK_HAL3_JPEG_DIMENSION_TEST");
                    const char* matrix_flag = std::getenv("QUARK_HAL3_JPEG_MATRIX_TEST");
                    const bool matrix = matrix_flag && std::strcmp(matrix_flag, "1") == 0;
                    const char* matrix_hardware = std::getenv("QUARK_HAL3_JPEG_MATRIX_HARDWARE_TEST");
                    const bool allow_matrix = matrix && matrix_hardware &&
                            std::strcmp(matrix_hardware, "1") == 0 && jpeg_matrix_contract_ready.load();
                    if ((!matrix || allow_matrix) && hardware && std::strcmp(hardware, "1") == 0 &&
                            dimensions && std::strcmp(dimensions, "1") == 0 &&
                            jpeg_test_input_validated.load()) {
                        std::fputs("jpeg_hardware_test start_allowed validated_input=1\n", stderr);
                    } else {
                        std::fprintf(stderr, "jpeg_dry_run blocked_hardware_start fd=%d path=%s\n", fd, path);
                        std::fputs("jpeg_dry_run expected_exit=86 before DMA and vendor error callback\n", stderr);
                        std::fflush(stderr);
                        _exit(86);
                    }
                }
                if (argument && static_cast<uint32_t>(request) != 0x40106704u) {
                    uint32_t words[12]{};
                    std::memcpy(words, argument, sizeof(words));
                    if (static_cast<uint32_t>(request) == 0x40306705u) {
                        const char* full_hd = std::getenv("QUARK_HAL3_JPEG_1080P_TEST");
                        const bool hd_profile = full_hd && std::strcmp(full_hd, "1") == 0;
                        const uint32_t y_bytes = hd_profile ? 2088960u : 327680u;
                        const uint32_t uv_bytes = hd_profile ? 1036800u : 153600u;
                        bool valid = words[3] == 0 && words[4] == y_bytes && words[6] == 0 &&
                                words[7] == uv_bytes && words[9] == 0 && words[10] == 0 && words[11] == 0;
                        const char* matrix_flag = std::getenv("QUARK_HAL3_JPEG_MATRIX_TEST");
                        if (matrix_flag && std::strcmp(matrix_flag, "1") == 0) {
                            valid = jpeg_matrix_contract_ready.load() &&
                                    words[1] == jpeg_matrix_source_fd.load() && words[3] == 0 &&
                                    words[4] == jpeg_matrix_y_bytes.load() && words[6] == 0 &&
                                    words[7] > 0 && words[7] <= jpeg_matrix_uv_bytes.load() &&
                                    static_cast<uint64_t>(words[4]) + words[7] <= jpeg_matrix_source_capacity.load() &&
                                    words[9] == 0 && words[10] == 0 && words[11] == 0;
                        }
                        jpeg_test_input_validated.store(valid);
                        std::fprintf(stderr, "jpeg_hardware_test input_validated=%d\n", valid);
                    }

                    std::fprintf(stderr, "jpeg_dry_run buffer ioctl=%#x path=%s\n", request, path);
                    for (unsigned i = 0; i < 12; ++i)
                        std::fprintf(stderr, "jpeg_dry_run word offset=%u value=%#x decimal=%u\n", i*4, words[i], words[i]);
                    struct stat info{};
                    const int checked = fstat(static_cast<int>(words[1]), &info);
                    std::fprintf(stderr, "jpeg_dry_run fd=%u stat=%d bytes=%lld\n", words[1], checked,
                            checked == 0 ? static_cast<long long>(info.st_size) : -1LL);
                }
            }
        }
    }
    return real(fd, request, argument);
}

// Isolated OMX JPEG plane-offset diagnostics; hardware start stays blocked.
namespace {
uint32_t jpeg_frame_offset_index = 0xffffffffu;
bool jpeg_dry_run_enabled() {
    const char* flag = std::getenv("QUARK_HAL3_JPEG_DRY_RUN_TEST");
    return flag && std::strcmp(flag, "1") == 0;
}
template <typename Fn> Fn jpeg_codec_function(const char* symbol) {
    void* library = dlopen("libqomx_jpegenc.so", RTLD_NOW | RTLD_NOLOAD);
    return library ? reinterpret_cast<Fn>(dlsym(library, symbol)) : nullptr;
}
}
extern "C" uint32_t qomx_component_get_extension_index(void* component, char* name, uint32_t* index) {
    using Fn = uint32_t (*)(void*, char*, uint32_t*);
    static Fn real = jpeg_codec_function<Fn>("qomx_component_get_extension_index");
    if (!real) return 0x80001001u;
    const uint32_t result = real(component, name, index);
    if (jpeg_dry_run_enabled() && name && index && result == 0) {
        std::fprintf(stderr, "jpeg_omx extension name=%s index=%#x\n", name, *index);
        if (std::strstr(name, "bufferOffset")) jpeg_frame_offset_index = *index;
    }
    return result;
}
extern "C" uint32_t qomx_component_set_parameter(void* component, uint32_t index, void* parameters) {
    using Fn = uint32_t (*)(void*, uint32_t, void*);
    static Fn real = jpeg_codec_function<Fn>("qomx_component_set_parameter");
    if (!real) return 0x80001001u;
    uint32_t repaired_jpeg_port[24]{};
    const char* dimension_test = std::getenv("QUARK_HAL3_JPEG_DIMENSION_TEST");
    if (dimension_test && std::strcmp(dimension_test, "1") == 0 &&
            jpeg_dry_run_enabled() && parameters && index == 0x02000001u) {
        uint32_t size = 0;
        std::memcpy(&size, parameters, sizeof(size));
        if (size == sizeof(repaired_jpeg_port)) {
            std::memcpy(repaired_jpeg_port, parameters, sizeof(repaired_jpeg_port));
            const bool empty_dimensions = repaired_jpeg_port[12] == 0 && repaired_jpeg_port[13] == 0;
            const bool image_port = repaired_jpeg_port[9] == 2;
            const char* full_hd_flag = std::getenv("QUARK_HAL3_JPEG_1080P_TEST");
            const bool full_hd = full_hd_flag && std::strcmp(full_hd_flag, "1") == 0;
            const char* uhd_flag = std::getenv("QUARK_HAL3_JPEG_UHD_TEST");
            const bool uhd = uhd_flag && std::strcmp(uhd_flag, "1") == 0;
            uint32_t width = uhd ? 3840u : full_hd ? 1920u : 640u;
            uint32_t height = uhd ? 2160u : full_hd ? 1080u : 480u;
            const char* matrix_flag = std::getenv("QUARK_HAL3_JPEG_MATRIX_TEST");
            const bool matrix = matrix_flag && std::strcmp(matrix_flag, "1") == 0;
            if (matrix) {
                const char* ws = std::getenv("QUARK_HAL3_JPEG_WIDTH");
                const char* hs = std::getenv("QUARK_HAL3_JPEG_HEIGHT");
                char *we = nullptr, *he = nullptr;
                const unsigned long w = ws ? std::strtoul(ws, &we, 10) : 0;
                const unsigned long h = hs ? std::strtoul(hs, &he, 10) : 0;
                if (!ws || !hs || !we || !he || *we || *he || !w || !h ||
                        w > 8192 || h > 8192 || (w & 1) || (h & 1)) return 0x80001005u;
                width = static_cast<uint32_t>(w);
                height = static_cast<uint32_t>(h);
            }
            const uint64_t stride = repaired_jpeg_port[14], scanline = repaired_jpeg_port[15];
            const uint64_t required = stride * scanline * 3u / 2u;
            const bool bounded_layout = stride >= width && stride <= ((width + 127u) & ~127u) &&
                    scanline >= height && scanline <= ((height + 127u) & ~127u) &&
                    required > 0 && required <= 64u * 1024u * 1024u &&
                    repaired_jpeg_port[6] >= required && repaired_jpeg_port[6] <= 64u * 1024u * 1024u;
            const bool tested_input = repaired_jpeg_port[2] == 0 && repaired_jpeg_port[3] == 0 &&
                    bounded_layout && repaired_jpeg_port[18] == 0x7f000300u;
            const bool tested_output = repaired_jpeg_port[2] == 1 && repaired_jpeg_port[3] == 1 &&
                    repaired_jpeg_port[6] > 0 && repaired_jpeg_port[6] <= 64u * 1024u * 1024u &&
                    repaired_jpeg_port[17] == 2;
            if (empty_dimensions && image_port && (tested_input || tested_output)) {
                repaired_jpeg_port[12] = width;
                repaired_jpeg_port[13] = height;
                parameters = repaired_jpeg_port;
                std::fprintf(stderr, "jpeg_dimension_test port=%u dimensions=%ux%u local_copy=1\n",
                        repaired_jpeg_port[2], width, height);
            } else std::fputs("jpeg_dimension_test skipped unrecognized port\n", stderr);
        }
    }
    if (jpeg_dry_run_enabled() && parameters && index == 0x02000001u) {
        uint32_t size = 0;
        std::memcpy(&size, parameters, sizeof(size));
        if (size >= 48 && size <= 256) {
            uint32_t words[32]{};
            const size_t bytes = size < sizeof(words) ? size : sizeof(words);
            std::memcpy(words, parameters, bytes);
            std::fprintf(stderr, "jpeg_omx port_definition bytes=%u captured=%zu\n", size, bytes);
            for (unsigned i = 0; i < bytes / sizeof(uint32_t); ++i)
                std::fprintf(stderr, "jpeg_omx port_word offset=%u value=%#x decimal=%u\n", i*4, words[i], words[i]);
        } else std::fprintf(stderr, "jpeg_omx unexpected_port_size=%u\n", size);
    }
    if (jpeg_dry_run_enabled() && parameters && index == jpeg_frame_offset_index) {
        uint32_t values[5]{};
        std::memcpy(values, parameters, sizeof(values));
        std::fprintf(stderr, "jpeg_omx offsets index=%#x words=%u,%u,%u,%u,%u\n", index,
                values[0], values[1], values[2], values[3], values[4]);
    }
    const uint32_t result = real(component, index, parameters);
    if (jpeg_dry_run_enabled()) std::fprintf(stderr, "jpeg_omx set_parameter index=%#x result=%#x\n", index, result);
    return result;
}
