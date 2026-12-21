// Isolated integration module. Never replaces camera.apq8084 in this stage.
#include <hardware/camera.h>
#include <system/camera_metadata.h>
#include <log/log.h>
#include <cutils/properties.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <mutex>
#include "StaticMetadataV36.h"
#include "PoolAdapterV44.h"
#include "RearTorch.h"

namespace {
std::mutex module_lock;
const camera_module_t* vendor = nullptr;
void* adapter_handle = nullptr;
void* vfe_trace_handle_v183 = nullptr;
void (*prepare_open)() = nullptr;
void (*prepare_close)() = nullptr;
hw_device_t* active_device = nullptr;
int (*vendor_close)(hw_device_t*) = nullptr;
quark_torch::RearTorch rear_torch;
const camera_module_callbacks_t* module_callbacks = nullptr;

// Deliver callbacks after releasing module_lock to allow framework reentry.
struct TorchStatus {
    const camera_module_callbacks_t* callbacks = nullptr;
    torch_mode_status_t status = TORCH_MODE_STATUS_NOT_AVAILABLE;

    void update(torch_mode_status_t value) {
        callbacks = module_callbacks;
        status = value;
    }

    ~TorchStatus() {
        if (callbacks && callbacks->torch_mode_status_change) {
            callbacks->torch_mode_status_change(callbacks, "0", status);
        }
    }
};

__attribute__((constructor)) void enable_provider_smoke_if_selected() {
    char enabled[PROPERTY_VALUE_MAX] = {};
    if (property_get("ro.hardware.camera", enabled, "") <= 0 ||
            std::strcmp(enabled, "quark_hal3_test") != 0) return;
    const struct { const char* key; const char* value; } flags[] = {
        {"QUARK_HAL3_INTEGRATION_TEST", "1"},
        {"QUARK_HAL3_ADAPTER_PATH_TEST", "/system/lib/libquark_camera_hal3_probe_override.so"},
        {"QUARK_HAL3_DEVICE_FACADE_TEST", "1"},
        {"QUARK_HAL3_POOL_ADAPTER_TEST", "1"},
        {"QUARK_HAL3_TRACE_FRAME_META", "1"},
        {"QUARK_HAL3_REQUEST_MAP_PATH", "/data/cam/quark-hal3-request-map-rom.bin"},
        {"QUARK_HAL3_BATCH_MAP_READ_TEST", "1"},
        {"QUARK_HAL3_METADATA_MAP_TEST", "1"},
        {"QUARK_HAL3_PREVIEW_FPS_30_V196_TEST", "1"},
        {"QUARK_HAL3_PREVIEW_FIXED_EXPOSURE_V197_TEST", "0"}, // v225: bounded 30fps exposure
        {"QUARK_HAL3_DRAIN_FLUSH_TEST", "1"},
        {"QUARK_HAL3_THREE_STREAMS_TEST", "1"},
        {"QUARK_HAL3_RESULT_POLICY_TEST", "1"},
        {"QUARK_HAL3_OPTIONAL_STATIC_TEST", "1"},
        {"QUARK_HAL3_TEMPLATE_DEFAULTS_TEST", "1"},
        {"QUARK_HAL3_TEMPLATE_DEFAULTS_ONLY_TEST", "1"},
        {"QUARK_HAL3_IDLE_FLUSH_TEST", "1"},
        {"QUARK_HAL3_CONFIGURE_HANDOFF_TEST", "1"},
        {"QUARK_HAL3_CONSUMER_USAGE_TEST", "0"},
        {"QUARK_HAL3_CPU_VIDEO_POOL_TEST", "0"},
        {"QUARK_HAL3_CLOSE_ERROR_LEDGER_TEST", "1"},
        {"QUARK_HAL3_CLOSE_RETURN_BUFFERS_TEST", "1"},
        {"QUARK_HAL3_SESSION_RESET_TEST", "1"},
        {"QUARK_HAL3_SENSOR_RESULT_BRIDGE_TEST", "1"},
        {"QUARK_HAL3_CACHED_INTERNAL_POOL_TEST", "1"},
        {"QUARK_HAL3_ASYNC_IMPORT_TEST", "1"},
        {"QUARK_HAL3_IMPORT_CLIENT_BUFFERS_TEST", "1"},
        {"QUARK_HAL3_SKIP_REGISTRATION_TEST", "1"},
    };
    for (const auto& flag : flags) setenv(flag.key, flag.value, 1);
    ALOGI("QuarkHAL3RegistrationV120: foreign handle substitution disabled; backend handles preserved");
}

int load_vendor_locked() {
    const char* enabled = std::getenv("QUARK_HAL3_INTEGRATION_TEST");
    if (!enabled || std::strcmp(enabled, "1") != 0) return -EPERM;
    if (vendor) return 0;
    const char* vfe_trace_path_v183 =
            "/vendor/lib/libquark_camera_daemon_trace.so";
    vfe_trace_handle_v183 = dlopen(vfe_trace_path_v183, RTLD_NOW | RTLD_GLOBAL);
    if (!vfe_trace_handle_v183) {
        ALOGE("vfe_trace_interposer_v183 load failed: %s", dlerror());
        return -ENODEV;
    }
    ALOGI("vfe_trace_interposer_v183 loaded in mediaserver");
    const char* path = std::getenv("QUARK_HAL3_ADAPTER_PATH_TEST");
    if (!path || !*path) return -EINVAL;
    adapter_handle = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!adapter_handle) {
        ALOGE("QuarkHAL3Integration: adapter load: %s", dlerror());
        return -ENODEV;
    }
    using SetVendor = void (*)(void*);
    auto set_vendor = reinterpret_cast<SetVendor>(dlsym(adapter_handle, "quark_hal3_set_vendor_handle"));
    prepare_open = reinterpret_cast<void (*)()>(dlsym(adapter_handle, "quark_hal3_prepare_camera_open"));
    prepare_close = reinterpret_cast<void (*)()>(dlsym(adapter_handle, "quark_hal3_prepare_camera_close"));
    if (!set_vendor || !prepare_open || !prepare_close) return -ENOSYS;
    const hw_module_t* module = nullptr;
    int result = 0;
    const char* private_vendor = std::getenv("QUARK_HAL3_VENDOR_PATH_TEST");
    if (private_vendor && *private_vendor) {
        void* handle = dlopen(private_vendor, RTLD_NOW | RTLD_LOCAL);
        auto* loaded = handle ? reinterpret_cast<hw_module_t*>(dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR)) : nullptr;
        if (!loaded || !loaded->id || std::strcmp(loaded->id, CAMERA_HARDWARE_MODULE_ID) != 0) {
            ALOGE("QuarkHAL3Integration: private vendor load: %s", dlerror());
            return -ENODEV;
        }
        loaded->dso = handle;
        module = loaded;
    } else {
        result = hw_get_module_by_class("camera", "vendor", &module);
    }
    if (result != 0 || !module) return result ? result : -ENODEV;
    const auto* candidate = reinterpret_cast<const camera_module_t*>(module);
    if (!candidate->get_camera_info || !candidate->get_number_of_cameras ||
            !module->methods || !module->methods->open || !module->dso) return -ENOSYS;
    set_vendor(module->dso);
    vendor = candidate;
    ALOGI("QuarkHAL3Integration: adapter and vendor module loaded");
    return 0;
}
int count_cameras() {
    std::lock_guard<std::mutex> guard(module_lock);
    const int load_result = load_vendor_locked();
    if (load_result != 0) {
        ALOGE("QuarkHAL3Integration: camera enumeration vendor_load_failed rc=%d",
                load_result);
        return 0;
    }
    const int count = vendor->get_number_of_cameras();
    ALOGI("QuarkHAL3Integration: camera enumeration count=%d module_api=%#x info=%d open=%d",
            count, vendor->common.module_api_version,
            vendor->get_camera_info != nullptr,
            (vendor->common.methods && vendor->common.methods->open) ? 1 : 0);
    return count;
}
camera_metadata_t* normalized_static_v36[2]{};
int integration_camera_info(int id, struct camera_info* info) {
    std::lock_guard<std::mutex> guard(module_lock);
    int result = load_vendor_locked();
    if (result != 0) return result;
    if (!info || id < 0 || id > 1 || id >= vendor->get_number_of_cameras()) return -EINVAL;
    *info = camera_info{};
    char selinux_context[128] = "unknown";
    const int context_fd = open("/proc/self/attr/current", O_RDONLY | O_CLOEXEC);
    if (context_fd >= 0) {
        const ssize_t context_size = read(context_fd, selinux_context,
                sizeof(selinux_context) - 1);
        close(context_fd);
        if (context_size > 0) {
            selinux_context[context_size] = '\0';
            if (selinux_context[context_size - 1] == '\n')
                selinux_context[context_size - 1] = '\0';
        }
    }
    ALOGI("QuarkHAL3Integration: info entry uid=%d context=%s id=%d",
            static_cast<int>(getuid()), selinux_context, id);
    result = vendor->get_camera_info(id, info);
    ALOGI("QuarkHAL3Integration: public info result uid=%d context=%s id=%d rc=%d api=%#x metadata=%p",
            static_cast<int>(getuid()), selinux_context, id, result,
            info->device_version, info->static_camera_characteristics);
    if (result == -ENOSYS || result == -EPERM) {
        // This vendor's public module callback is a stub. The same internal HAL3
        // entry point is exercised by quark_camera_hal_probe --direct-info.
        using GetInfo = int (*)(int, camera_info*);
        auto direct_get_info = reinterpret_cast<GetInfo>(dlsym(vendor->common.dso,
                "_ZN7qcamera25QCamera3HardwareInterface10getCamInfoEiP11camera_info"));
        Dl_info public_origin{}, internal_origin{};
        dladdr(reinterpret_cast<void*>(vendor->get_camera_info), &public_origin);
        if (direct_get_info) dladdr(reinterpret_cast<void*>(direct_get_info), &internal_origin);
        char selinux_context[128] = "unknown";
        const int context_fd = open("/proc/self/attr/current", O_RDONLY | O_CLOEXEC);
        if (context_fd >= 0) {
            const ssize_t context_size = read(context_fd, selinux_context,
                    sizeof(selinux_context) - 1);
            close(context_fd);
            if (context_size > 0) {
                selinux_context[context_size] = '\0';
                if (context_size > 0 && selinux_context[context_size - 1] == '\n')
                    selinux_context[context_size - 1] = '\0';
            }
        }
        ALOGI("QuarkHAL3Integration: info origin uid=%d context=%s dso=%p public=%s internal=%s",
                static_cast<int>(getuid()), selinux_context, vendor->common.dso,
                public_origin.dli_fname ? public_origin.dli_fname : "?",
                internal_origin.dli_fname ? internal_origin.dli_fname : "?");
        if (!direct_get_info) {
            ALOGE("QuarkHAL3Integration: internal HAL3 getCamInfo symbol is missing");
            return result;
        }
        camera_info raw{};
        result = direct_get_info(id, &raw);
        if (result != 0) {
            ALOGE("QuarkHAL3Integration: internal HAL3 getCamInfo id=%d failed rc=%d",
                    id, result);
            return result;
        }
        if (!raw.static_camera_characteristics) {
            const auto* slots = static_cast<const camera_metadata_t* const*>(
                    dlsym(vendor->common.dso, "_ZN7qcamera15gStaticMetadataE"));
            using InitMetadata = int (*)(int);
            auto init_metadata = reinterpret_cast<InitMetadata>(dlsym(vendor->common.dso,
                    "_ZN7qcamera25QCamera3HardwareInterface18initStaticMetadataEi"));
            if (!slots || !init_metadata) {
                ALOGE("QuarkHAL3Integration: vendor static metadata symbols are missing");
                return -ENOSYS;
            }
            if (!slots[id]) {
                result = init_metadata(id);
                if (result != 0) {
                    ALOGE("QuarkHAL3Integration: initStaticMetadata id=%d failed rc=%d",
                            id, result);
                    return result;
                }
            }
            raw.static_camera_characteristics = slots[id];
            if (!raw.static_camera_characteristics) {
                camera_info refreshed{};
                const int refresh_result = direct_get_info(id, &refreshed);
                ALOGI("QuarkHAL3Integration: metadata retry id=%d rc=%d api=%#x metadata=%p slot=%p",
                        id, refresh_result, refreshed.device_version,
                        refreshed.static_camera_characteristics, slots[id]);
                if (refresh_result == 0 && refreshed.static_camera_characteristics)
                    raw = refreshed;
            }
        }
        if (!raw.static_camera_characteristics) {
            ALOGE("QuarkHAL3Integration: HAL3 getCamInfo id=%d returned no static metadata", id);
            return -ENODATA;
        }
        *info = raw;
        ALOGI("QuarkHAL3Integration: camera %d info recovered through internal HAL3 entry point",
                id);
    } else if (result != 0) {
        ALOGE("QuarkHAL3Integration: vendor get_camera_info id=%d failed rc=%d", id, result);
        return result;
    }
    if (!normalized_static_v36[id])
        normalized_static_v36[id] = quark_static_metadata_v36(id, info->static_camera_characteristics);
    if (!normalized_static_v36[id]) return -ENOMEM;
    info->static_camera_characteristics = normalized_static_v36[id];
    if (info->device_version != CAMERA_DEVICE_API_VERSION_3_0 ||
            !info->static_camera_characteristics ||
            validate_camera_metadata_structure(info->static_camera_characteristics, nullptr) != 0) {
        ALOGE("QuarkHAL3Integration: camera %d did not supply valid HAL3 metadata", id);
        return -ENODEV;
    }
    info->device_version = CAMERA_DEVICE_API_VERSION_3_2;
    return 0;
}
char active_camera_name[16]{};
int reopen_native_backend(camera3_device_t** output) {
    std::lock_guard<std::mutex> guard(module_lock);
    if(!output || !vendor || !active_device)return -EINVAL;
    *output=nullptr;prepare_open();hw_device_t* opened=nullptr;
    const int result=vendor->common.methods->open(&vendor->common,active_camera_name,&opened);
    if(result!=0)return result;
    if(!opened || !opened->close || opened->version!=CAMERA_DEVICE_API_VERSION_3_0) {
        if(opened && opened->close)opened->close(opened);return -ENODEV;
    }
    *output=reinterpret_cast<camera3_device_t*>(opened);return 0;
}
int close_device(hw_device_t* device) {
    TorchStatus torch_status;
    int (*close_fn)(hw_device_t*) = nullptr;
    {
        std::lock_guard<std::mutex> guard(module_lock);
        if (!device || device != active_device || !vendor_close) return -EINVAL;
        close_fn = vendor_close;
        device->close = close_fn;
    }
    const bool facade=quark_pool_v44::is_facade(reinterpret_cast<camera3_device_t*>(device));
    prepare_close();
    quark_pool_v44::before_close(reinterpret_cast<camera3_device_t*>(device));
    const int result = facade?quark_pool_v44::close_backend(reinterpret_cast<camera3_device_t*>(device)):close_fn(device);
    quark_pool_v44::after_close();
    {
        std::lock_guard<std::mutex> guard(module_lock);
        active_device = nullptr;
        vendor_close = nullptr;
        torch_status.update(TORCH_MODE_STATUS_AVAILABLE_OFF);
    }
    if(facade)delete reinterpret_cast<camera3_device_t*>(device);
    return result;
}
int open_device(const hw_module_t* module, const char* name, hw_device_t** output) {
    TorchStatus torch_status;
    std::lock_guard<std::mutex> guard(module_lock);
    int result = load_vendor_locked();
    if (result != 0) return result;
    if (!name || !output) return -EINVAL;
    *output = nullptr;
    char* end = nullptr;
    const long id = std::strtol(name, &end, 10);
    if (end == name || *end || id < 0 || id >= vendor->get_number_of_cameras()) return -EINVAL;
    if (active_device) return -EBUSY; // Multi-camera concurrency is not validated yet.
    if (rear_torch.active()) {
        result = rear_torch.disable();
        if (result != 0) return result;
        torch_status.update(TORCH_MODE_STATUS_AVAILABLE_OFF);
    }
    prepare_open();
    hw_device_t* opened = nullptr;
    result = vendor->common.methods->open(&vendor->common, name, &opened);
    ALOGI("QuarkHAL3Integration: vendor open name=%s rc=%d device=%p version=%#x",
            name, result, opened, opened ? opened->version : 0);
    if (result != 0) return result;
    if (!opened || !opened->close) return -ENODEV;
    if (opened->version != CAMERA_DEVICE_API_VERSION_3_0) {
        opened->close(opened);
        return -ENODEV;
    }
    int (*original_close)(hw_device_t*)=opened->close;
    std::snprintf(active_camera_name,sizeof(active_camera_name),"%ld",id);
    camera_info pool_info{};
    const char* facade_flag=std::getenv("QUARK_HAL3_DEVICE_FACADE_TEST");
    const bool use_facade=facade_flag && std::strcmp(facade_flag,"1")==0;
    const char* pool_flag = std::getenv("QUARK_HAL3_POOL_ADAPTER_TEST");
    ALOGI("QuarkHAL3OpenTraceV116: flags id=%ld facade=%d pool=%d backend_device_api=%#x",
        id,use_facade,pool_flag && std::strcmp(pool_flag,"1")==0,
        static_cast<unsigned>(opened->version));
    if(use_facade && (!pool_flag || std::strcmp(pool_flag,"1")!=0)) {
        prepare_close();opened->close(opened);return -EINVAL;
    }
    if (pool_flag && std::strcmp(pool_flag, "1") == 0) {
        result = vendor->get_camera_info(static_cast<int>(id), &pool_info);
        camera3_device_t* facade=nullptr;bool installed=false;
        if(result==0 && use_facade) {
            facade=new camera3_device_t{};
            facade->common.tag=opened->tag;facade->common.version=CAMERA_DEVICE_API_VERSION_3_2;
            facade->common.module=const_cast<hw_module_t*>(module);facade->common.close=close_device;
            facade->ops=reinterpret_cast<camera3_device_t*>(opened)->ops;
            installed=quark_pool_v44::install_facade(facade,reinterpret_cast<camera3_device_t*>(opened),
                pool_info.static_camera_characteristics,prepare_close,prepare_open,reopen_native_backend);
        } else if(result==0) {
            installed=quark_pool_v44::install(reinterpret_cast<camera3_device_t*>(opened),
                pool_info.static_camera_characteristics,prepare_close,prepare_open);
        }
        if(result!=0 || !installed) {
            ALOGE("QuarkHAL3OpenTraceV116: pool install failed id=%ld result=%d installed=%d facade=%d",
                id,result,installed,facade!=nullptr);
            delete facade;prepare_close();original_close(opened);return result?result:-ENODEV;
        }
        if(facade)opened=&facade->common;
        ALOGI("QuarkHAL3OpenTraceV116: pool install ok id=%ld facade=%d public_device_api=%#x",
            id,facade!=nullptr,static_cast<unsigned>(opened->version));
    }
    ALOGI("QuarkHAL3OpenTraceV116: open return id=%ld device_api=%#x",
        id,static_cast<unsigned>(opened->version));
    active_device = opened;
    vendor_close = original_close;
    opened->close = close_device;
    *output = opened;
    torch_status.update(TORCH_MODE_STATUS_NOT_AVAILABLE);
    return 0;
}
int set_callbacks(const camera_module_callbacks_t* callbacks) {
    if (!callbacks) return -EINVAL;
    std::lock_guard<std::mutex> guard(module_lock);
    const int result = load_vendor_locked();
    if (result != 0) {
        ALOGE("QuarkHAL3Integration: set_callbacks backend load failed rc=%d", result);
        return result;
    }
    ALOGI("QuarkHAL3Integration: set_callbacks backend ready module_api=%#x", vendor->common.module_api_version);
    // Forward status notifications only when the wrapped vendor module
    // implements the callbacks API. Quark's camera topology is otherwise fixed.
    if (vendor->common.module_api_version >= CAMERA_MODULE_API_VERSION_2_1 &&
            vendor->set_callbacks) {
        const int callback_result = vendor->set_callbacks(callbacks);
        if (callback_result != 0) return callback_result;
    }
    module_callbacks = callbacks;
    return 0;
}

int set_torch_mode(const char* camera_id, bool enabled) {
    if (!camera_id) return -EINVAL;
    if (std::strcmp(camera_id, "1") == 0) return -ENOSYS;
    if (std::strcmp(camera_id, "0") != 0) return -EINVAL;

    TorchStatus torch_status;
    std::lock_guard<std::mutex> guard(module_lock);
    if (active_device) return std::strcmp(active_camera_name, "0") == 0 ? -EBUSY : -EUSERS;
    const int result = enabled ? rear_torch.enable() : rear_torch.disable();
    ALOGI("quark_system_torch enabled=%d rc=%d", enabled, result);
    if (result != 0) return result;
    torch_status.update(enabled ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
    return 0;
}

void vendor_tags(vendor_tag_ops_t* operations) {
    std::lock_guard<std::mutex> guard(module_lock);
    if (!operations) return;
    std::memset(operations, 0, sizeof(*operations));
    if (load_vendor_locked() == 0 && vendor->get_vendor_tag_ops) vendor->get_vendor_tag_ops(operations);
}
hw_module_methods_t methods = {.open = open_device};
}
extern "C" int quark_hal3_capability_blob_v37(int id, const void** output, size_t* size) {
    std::lock_guard<std::mutex> guard(module_lock);
    if (!output || !size || id < 0 || id > 1) return -EINVAL;
    *output = nullptr; *size = 0;
    const char* enabled = std::getenv("QUARK_HAL3_DUMP_CAPABILITIES_TEST");
    if (!enabled || std::strcmp(enabled, "1") != 0) return -EPERM;
    int result = load_vendor_locked();
    if (result != 0) return result;
    camera_info info{};
    if (vendor->get_camera_info(id, &info) != 0) return -ENODEV;
    void* initializer = dlsym(vendor->common.dso,
            "_ZN7qcamera25QCamera3HardwareInterface16initCapabilitiesEi");
    auto* table = static_cast<const void* const*>(dlsym(vendor->common.dso, "_ZN7qcamera14gCamCapabilityE"));
    Dl_info owner{};
    // Installed initializer allocates, copies and queries exactly 0x1a18 bytes.
    if (!initializer || !table || !dladdr(initializer, &owner) || !owner.dli_fbase)
        return -ENOTSUP;
    const uintptr_t initializer_offset = reinterpret_cast<uintptr_t>(initializer) - reinterpret_cast<uintptr_t>(owner.dli_fbase);
    // The verified private ELF adds a 0x1000 relocation; both layouts allocate 0x1a18 bytes.
    if (initializer_offset != 0x2fdc1u && initializer_offset != 0x30dc1u) return -ENOTSUP;
    if (!table[id]) return -ENODEV;
    *output = table[id]; *size = 0x1a18u;
    return 0;
}
// Read-only test handshake; the public device is held open by the caller.
extern "C" int quark_hal3_drain_flush_active_v52(const camera3_device_t* device) {
    auto* c=quark_pool_v44::context(device);if(!c)return -EINVAL;
    std::lock_guard<std::mutex> guard(c->lock);
    return c->drain_flush_enabled?static_cast<int>(c->flushing):-EPERM;
}
extern "C" {
camera_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = CAMERA_HARDWARE_MODULE_ID,
        .name = "Quark isolated HAL3 integration test",
        .author = "Quark integration test",
        .methods = &methods,
    },
    .get_number_of_cameras = count_cameras,
    .get_camera_info = integration_camera_info,
    .set_callbacks = set_callbacks,
    .get_vendor_tag_ops = vendor_tags,
    .set_torch_mode = set_torch_mode,
};
}
