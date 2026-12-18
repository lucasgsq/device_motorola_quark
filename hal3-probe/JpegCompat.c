/* Compatibility for the ARM32 XT1225 camera and JPEG vendor libraries. */
#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <log/log.h>

#define LOG_TAG_JPEG "QuarkHal3Jpeg"
#define JPEG_HW_BATCH 0x4010670eU
#define JPEG_INPUT_ENQUEUE 0x40306705U
#define JPEG_OUTPUT_GET 0x40306709U

enum {
    PHOTO_WIDTH = 5248,
    PHOTO_HEIGHT = 3936,
    LUMA_BYTES = PHOTO_WIDTH * 3968,
    CHROMA_BYTES = LUMA_BYTES / 2,
    IMAGE_BYTES = LUMA_BYTES + CHROMA_BYTES,
};

struct JpegBuffer {
    uint32_t type;
    int fd;
    void *address;
    uint32_t y_offset, y_length, bytes_done;
    uint32_t uv_offset, uv_length;
    uint32_t mcu_rows, offset, plane2_offset, plane2_length;
};

struct JpegOutput {
    unsigned char *address;
    int fd;
    uint32_t length;
};

struct JpegCommand {
    uint32_t descriptor, mask, value;
};

_Static_assert(sizeof(struct JpegBuffer) == 48, "Unexpected JPEG ioctl ABI");
_Static_assert(sizeof(struct JpegOutput) == 12, "Unexpected JPEG callback ABI");
_Static_assert(sizeof(struct JpegCommand) == 12, "Unexpected JPEG register ABI");

typedef int (*Ioctl)(int, unsigned int, void *);
typedef int (*Encode)(void *, void *, void *);
typedef void (*Complete)(int, unsigned int, unsigned int, struct JpegOutput *, void *);

static Ioctl vendor_ioctl;
static Encode vendor_encode;
static Complete vendor_complete;
static void *(*jpeg_output_pointer)(const void *, int);
static int (*jpeg_output_size)(const void *, int);
static void *jpeg_library;
enum {
    FRONT_WIDTH = 1920,
    FRONT_HEIGHT = 1080,
    FRONT_SCANLINES = 1088,
    FRONT_LUMA = FRONT_WIDTH * FRONT_SCANLINES,
    FRONT_CHROMA = FRONT_LUMA / 2,
    FRONT_FE_READY = 1,
    FRONT_MCU_READY = 2,
    FRONT_INPUT_READY = 4,
};

static int front_capture;
static int front_device = -1;
static unsigned int front_ready;
static uint32_t front_encoded_bytes;
static int fullres_device = -1;
static uint32_t fullres_encoded_bytes;

struct VendorStream { int type; unsigned int width, height; int format; };
struct VendorBuffer { const struct VendorStream *stream; void *handle; int status, acquire, release; };
struct VendorRequest {
    unsigned int frame;
    const void *settings;
    const struct VendorBuffer *input;
    unsigned int count;
    const struct VendorBuffer *output;
};
struct MetadataEntry {
    size_t index;
    uint32_t tag;
    uint8_t type;
    size_t count;
    union { const int32_t *i32; const void *pointer; } data;
};
typedef int (*Submit)(void *, struct VendorRequest *);
typedef int (*FindMetadata)(const void *, uint32_t, struct MetadataEntry *);
typedef int (*UpdateMetadata)(void *, size_t, const void *, size_t, struct MetadataEntry *);

static Submit vendor_submit;


static int command_is(const struct JpegCommand *command, unsigned int reg,
                      uint32_t mask, uint32_t value) {
    return (command->descriptor >> 16) == reg &&
           (command->descriptor & 15) == 1 &&
           command->mask == mask && command->value == value;
}

static int fix_registers(int fd, unsigned int request, const uint32_t *batch) {
    const struct JpegCommand *commands = (const void *)(batch + 1);

    /* The MP4/JPEG application requests 1920x1080; the allocator pads Y
     * to 1088 rows. Only rewrite the audited zero-height, 1920-stride batch. */
    if (__atomic_load_n(&front_capture, __ATOMIC_ACQUIRE) && *batch == 12 &&
        command_is(commands, 0x60, UINT32_MAX, 0xffff077fU) &&
        command_is(commands + 1, 0x64, 0xffffU, FRONT_WIDTH) &&
        command_is(commands + 2, 0x68, UINT32_MAX, 0xffff077fU) &&
        command_is(commands + 3, 0x6c, 0xffffU, FRONT_WIDTH)) {
        uint32_t corrected[37];
        memcpy(corrected, batch, sizeof(corrected));
        corrected[3] = ((FRONT_HEIGHT - 1U) << 16) | (FRONT_WIDTH - 1U);
        corrected[9] = ((FRONT_HEIGHT / 2U - 1U) << 16) | (FRONT_WIDTH - 1U);
        __atomic_store_n(&front_device, fd, __ATOMIC_RELEASE);
        const int rc = vendor_ioctl(fd, request, corrected);
        if (!rc)
            __atomic_fetch_or(&front_ready, FRONT_FE_READY, __ATOMIC_RELEASE);
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG, "quark_front_jpeg_cfg fe=%d", rc);
        return rc;
    }
    if (*batch == 10 && __atomic_load_n(&front_device, __ATOMIC_ACQUIRE) == fd &&
        (__atomic_load_n(&front_ready, __ATOMIC_ACQUIRE) & FRONT_FE_READY) &&
        command_is(commands, 0x13c, UINT32_MAX, 0x83U) &&
        command_is(commands + 1, 0x140, 0x1fffffffU, UINT32_MAX) &&
        command_is(commands + 2, 0x2e8, 0x1fffU, UINT32_MAX)) {
        uint32_t corrected[31];
        memcpy(corrected, batch, sizeof(corrected));
        const unsigned int columns = FRONT_WIDTH / 16, rows = FRONT_SCANLINES / 16;
        corrected[6] = ((rows - 1U) << 16) | (columns - 1U);
        corrected[9] = rows - 1U;
        const int rc = vendor_ioctl(fd, request, corrected);
        if (!rc)
            __atomic_fetch_or(&front_ready, FRONT_MCU_READY, __ATOMIC_RELEASE);
        return rc;
    }

    /* FE transfer bounds use visible rows and byte widths. */
    if (*batch == 12 &&
        command_is(commands, 0x60, UINT32_MAX, 0xffff147fU) &&
        command_is(commands + 2, 0x68, UINT32_MAX, 0xffff147fU)) {
        uint32_t corrected[37];
        memcpy(corrected, batch, sizeof(corrected));
        corrected[3] = ((PHOTO_HEIGHT - 1U) << 16) | (PHOTO_WIDTH - 1U);
        corrected[9] = ((PHOTO_HEIGHT / 2U - 1U) << 16) | (PHOTO_WIDTH - 1U);
        int rc = vendor_ioctl(fd, request, corrected);
        if (!rc)
            __atomic_store_n(&fullres_device, fd, __ATOMIC_RELEASE);
        return rc;
    }

    /* 4:2:0 hardware counts are zero-based. Both axes underflowed. */
    if (*batch == 10 && __atomic_load_n(&fullres_device, __ATOMIC_ACQUIRE) == fd &&
        command_is(commands, 0x13c, UINT32_MAX, 0x83U) &&
        command_is(commands + 1, 0x140, 0x1fffffffU, UINT32_MAX) &&
        command_is(commands + 2, 0x2e8, 0x1fffU, UINT32_MAX)) {
        uint32_t corrected[31];
        memcpy(corrected, batch, sizeof(corrected));
        const unsigned int columns = PHOTO_WIDTH / 16, rows = PHOTO_HEIGHT / 16;
        corrected[6] = ((rows - 1U) << 16) | (columns - 1U);
        corrected[9] = rows - 1U;
        return vendor_ioctl(fd, request, corrected);
    }
    return vendor_ioctl(fd, request, (void *)batch);
}

static int jpeg_ioctl(int fd, unsigned int request, void *argument) {
    if (!argument)
        return vendor_ioctl(fd, request, argument);
    if (request == JPEG_HW_BATCH)
        return fix_registers(fd, request, argument);

    const struct JpegBuffer *buffer = argument;
    if (__atomic_load_n(&front_device, __ATOMIC_ACQUIRE) == fd) {
        const unsigned int ready = __atomic_load_n(&front_ready, __ATOMIC_ACQUIRE);
        if (request == JPEG_INPUT_ENQUEUE) {
            if ((ready & (FRONT_FE_READY | FRONT_MCU_READY)) !=
                        (FRONT_FE_READY | FRONT_MCU_READY) ||
                buffer->y_length != FRONT_LUMA || buffer->y_offset ||
                buffer->uv_length || buffer->uv_offset || buffer->plane2_offset ||
                buffer->plane2_length || buffer->offset) {
                errno = EINVAL;
                return -1;
            }
            struct JpegBuffer corrected = *buffer;
            corrected.uv_length = FRONT_CHROMA;
            const int rc = vendor_ioctl(fd, request, &corrected);
            if (!rc)
                __atomic_fetch_or(&front_ready, FRONT_INPUT_READY, __ATOMIC_RELEASE);
            return rc;
        }
        if ((request & 0xffffU) == 0x6704U &&
            ready != (FRONT_FE_READY | FRONT_MCU_READY | FRONT_INPUT_READY)) {
            errno = EINVAL;
            return -1;
        }
        if (request == JPEG_OUTPUT_GET &&
            ready == (FRONT_FE_READY | FRONT_MCU_READY | FRONT_INPUT_READY)) {
            const int rc = vendor_ioctl(fd, request, argument);
            if (!rc)
                __atomic_store_n(&front_encoded_bytes, buffer->bytes_done, __ATOMIC_RELEASE);
            return rc;
        }
    }
    if (request == JPEG_OUTPUT_GET &&
        __atomic_load_n(&fullres_device, __ATOMIC_ACQUIRE) == fd) {
        int rc = vendor_ioctl(fd, request, argument);
        if (!rc)
            __atomic_store_n(&fullres_encoded_bytes, buffer->bytes_done, __ATOMIC_RELEASE);
        return rc;
    }

    if (request == JPEG_INPUT_ENQUEUE && buffer->y_length == LUMA_BYTES &&
        !buffer->y_offset && !buffer->uv_offset && !buffer->uv_length &&
        !buffer->plane2_offset && !buffer->plane2_length && !buffer->offset) {
        struct JpegBuffer corrected = *buffer;
        /* The kernel computes the UV address from the end of Y. */
        corrected.uv_length = CHROMA_BYTES;
        return vendor_ioctl(fd, request, &corrected);
    }
    return vendor_ioctl(fd, request, argument);
}

static int fix_jpeg_header(unsigned char *bytes, uint32_t size, uint32_t encoded_bytes,
                           unsigned int width, unsigned int height) {
    if (!bytes || size < 32 || size > IMAGE_BYTES || bytes[0] != 0xff || bytes[1] != 0xd8)
        return 0;

    unsigned char *sof = NULL;
    for (uint32_t pos = 2; pos + 4 < size;) {
        if (bytes[pos] != 0xff)
            return 0;
        while (pos < size && bytes[pos] == 0xff)
            ++pos;
        if (pos + 2 >= size)
            return 0;
        unsigned int marker = bytes[pos++];
        if (marker == 0xd9)
            return 0;
        unsigned int length = (bytes[pos] << 8) | bytes[pos + 1];
        if (length < 2 || length > size - pos)
            return 0;
        if (marker == 0xc0 && length == 17)
            sof = bytes + pos + 2;
        pos += length;
        if (marker != 0xda)
            continue;

        // mm-jpeg sets callback fd to zero. Correlate the returned scan
        // length with the hardware output and check the exact broken SOF.
        if (size - pos != encoded_bytes || !sof || sof[0] != 8 ||
            sof[1] || sof[2] || sof[3] || sof[4] || sof[5] != 3 || sof[7] != 0x22)
            return 0;
        sof[1] = height >> 8;
        sof[2] = height & 255;
        sof[3] = width >> 8;
        sof[4] = width & 255;
        return 1;
    }
    return 0;
}

static void jpeg_complete(int status, unsigned int client, unsigned int job,
                          struct JpegOutput *output, void *cookie) {
    uint32_t bytes = __atomic_exchange_n(&fullres_encoded_bytes, 0, __ATOMIC_ACQ_REL);
    if (!status && output && bytes && fix_jpeg_header(output->address, output->length, bytes, PHOTO_WIDTH, PHOTO_HEIGHT))
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                            "JPEG %ux%u complete (%u bytes)",
                            PHOTO_WIDTH, PHOTO_HEIGHT, output->length);
    const uint32_t front_bytes =
            __atomic_exchange_n(&front_encoded_bytes, 0, __ATOMIC_ACQ_REL);
    if (!status && output && front_bytes &&
        fix_jpeg_header(output->address, output->length, front_bytes, FRONT_WIDTH, FRONT_HEIGHT))
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                            "JPEG %ux%u complete (%u bytes)",
                            FRONT_WIDTH, FRONT_HEIGHT, output->length);
    /* On error this vendor callback still writes an empty camera3 JPEG
     * trailer at the end of the registered BLOB before returning ERROR. */
    if (status && !output) {
        if (!cookie || !jpeg_output_pointer || !jpeg_output_size)
            return;
        void *memory;
        int index;
        memcpy(&memory, (const char *)cookie + 0x19c, sizeof(memory));
        memcpy(&index, (const char *)cookie + 0x194, sizeof(index));
        if (!memory || index < 0)
            return;
        int capacity = jpeg_output_size(memory, index);
        if (capacity < 8 || capacity > 64 * 1024 * 1024)
            return;
        unsigned char *address = jpeg_output_pointer(memory, index);
        if ((uintptr_t)address >= (uintptr_t)-4095 || !address)
            return;
        struct JpegOutput empty = { .address = address, .fd = -1 };
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                            "jpeg_error_buffer_returned status=%d job=%u", status, job);
        vendor_complete(status, client, job, &empty, cookie);
        return;
    }
    vendor_complete(status, client, job, output, cookie);
}

static int replace_slot(void **slot, void *replacement) {
    int page_size = getpagesize();
    if (page_size <= 0)
        return 0;
    uintptr_t page = (uintptr_t)slot & ~((uintptr_t)page_size - 1);
    if (mprotect((void *)page, page_size, PROT_READ | PROT_WRITE))
        return 0;
    *slot = replacement;
    if (mprotect((void *)page, page_size, PROT_READ))
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG_JPEG, "Could not restore vendor RELRO");
    return 1;
}

static int submit_still(void *owner, struct VendorRequest *request) {
    if (!request || !request->settings || !request->output || request->count > 3)
        return vendor_submit(owner, request);
    const struct VendorStream *jpeg = NULL;
    for (unsigned int i = 0; i < request->count; ++i) {
        const struct VendorStream *stream = request->output[i].stream;
        if (stream && stream->format == 0x21)
            jpeg = stream;
    }
    if (!jpeg || jpeg->width != PHOTO_WIDTH || jpeg->height != PHOTO_HEIGHT)
        return vendor_submit(owner, request);

    void *library = dlopen("libcamera_metadata.so", RTLD_NOW);
    if (!library)
        return vendor_submit(owner, request);
    FindMetadata find = (FindMetadata)dlsym(library, "find_camera_metadata_ro_entry");
    UpdateMetadata update = (UpdateMetadata)dlsym(library, "update_camera_metadata_entry");
    void *(*clone)(const void *) = dlsym(library, "clone_camera_metadata");
    void (*release)(void *) = dlsym(library, "free_camera_metadata");
    struct MetadataEntry rotation = {0}, thumbnail = {0};
    int has_rotation = find && !find(request->settings, 0x70003, &rotation) &&
                       rotation.type == 1 && rotation.count == 1 &&
                       rotation.data.i32[0] != 0;
    int has_thumbnail = find && !find(request->settings, 0x70006, &thumbnail) &&
                        thumbnail.type == 1 && thumbnail.count == 2 &&
                        (thumbnail.data.i32[0] || thumbnail.data.i32[1]);

    /* Keep the frame in sensor orientation through CPP, and skip the
     * thumbnail path that reports a null JPEG output on this vendor stack. */
    struct VendorRequest adjusted = *request;
    void *metadata = update && clone && release && (has_rotation || has_thumbnail)
                     ? clone(request->settings) : NULL;
    if (metadata) {
        const int32_t zero[2] = {0, 0};
        if ((!has_rotation || !update(metadata, rotation.index, zero, 1, NULL)) &&
            (!has_thumbnail || !update(metadata, thumbnail.index, zero, 2, NULL))) {
            adjusted.settings = metadata;
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                                "full-size still compatibility rotation=%d thumbnail=%d",
                                has_rotation, has_thumbnail);
        }
    }
    int rc = vendor_submit(owner, &adjusted);
    if (metadata)
        release(metadata);
    dlclose(library);
    return rc;
}

static void install_still_metadata(void *vendor, void *base) {
    Submit submit = (Submit)dlsym(vendor,
        "_ZN7qcamera25QCamera3HardwareInterface21processCaptureRequestEP23camera3_capture_request");
    void **submit_slot = (void **)((char *)base + 0x7be80);
    if (!submit || *submit_slot != (void *)submit)
        return;
    vendor_submit = submit;
    if (!replace_slot(submit_slot, submit_still))
        vendor_submit = NULL;
}

static void install_jpeg_ioctl(void) {
    if (vendor_ioctl)
        return;
    /* Opening once also handles a first photo before the codec loads it. */
    if (!jpeg_library)
        jpeg_library = dlopen("/vendor/lib/libjpegehw.so", RTLD_NOW);
    if (!jpeg_library)
        jpeg_library = dlopen("libjpegehw.so", RTLD_NOW);
    if (!jpeg_library)
        jpeg_library = dlopen("/system/vendor/lib/libjpegehw.so", RTLD_NOW);
    void *symbol = jpeg_library ? dlsym(jpeg_library, "jpege_lib_input_buf_enq") : NULL;
    Dl_info info = {0};
    if (!symbol || !dladdr(symbol, &info) ||
        (uintptr_t)symbol - (uintptr_t)info.dli_fbase != 0x1e55)
        return;

    void **slot = (void **)((char *)info.dli_fbase + 0x6f48);
    Dl_info binding = {0};
    if (!dladdr(*slot, &binding) || !binding.dli_sname ||
        strcmp(binding.dli_sname, "ioctl"))
        return;
    vendor_ioctl = (Ioctl)*slot;
    if (!replace_slot(slot, jpeg_ioctl))
        vendor_ioctl = NULL;
}

typedef int (*HardwareInit)(void **, void *, void *, void *, void *);
typedef int (*HardwareRelease)(void *);
typedef void *(*SymbolLookup)(void *, const char *);

static HardwareInit hardware_init;
static HardwareRelease hardware_release;
static SymbolLookup codec_lookup;
static void *codec_library;

typedef int (*PostprocDeinit)(void *);
static PostprocDeinit vendor_deinit;
static pthread_key_t encode_owner_key;
static int encode_owner_key_ready;

struct HardwareSession {
    void *handle;
    void *postprocessor;
};
static struct HardwareSession sessions[8];
static unsigned char sessions_lock;

static void lock_sessions(void) {
    while (__atomic_test_and_set(&sessions_lock, __ATOMIC_ACQUIRE)) {
        /* Only pointer assignments are protected. */
    }
}

static void unlock_sessions(void) {
    __atomic_clear(&sessions_lock, __ATOMIC_RELEASE);
}

static void remember_hardware(void *handle) {
    void *processor = encode_owner_key_ready ?
            pthread_getspecific(encode_owner_key) : NULL;
    if (!handle || !processor)
        return;
    lock_sessions();
    for (unsigned i = 0; i < sizeof(sessions) / sizeof(sessions[0]); ++i) {
        if (!sessions[i].handle) {
            sessions[i] = (struct HardwareSession){handle, processor};
            break;
        }
    }
    unlock_sessions();
}

static void forget_hardware(void *handle) {
    if (!handle)
        return;
    lock_sessions();
    for (unsigned i = 0; i < sizeof(sessions) / sizeof(sessions[0]); ++i) {
        if (sessions[i].handle == handle) {
            sessions[i] = (struct HardwareSession){0};
            break;
        }
    }
    unlock_sessions();
}

static void release_retired_hardware(void *processor) {
    /* deinit has already stopped the postprocessor and shut down its JPEG
     * client. Reclaim only hardware handles acquired by this processor that
     * the vendor codec did not release during that teardown. */
    for (unsigned i = 0; i < sizeof(sessions) / sizeof(sessions[0]); ++i) {
        lock_sessions();
        void *handle = NULL;
        if (sessions[i].postprocessor == processor) {
            handle = sessions[i].handle;
            sessions[i] = (struct HardwareSession){0};
        }
        unlock_sessions();
        if (handle) {
            int fd = *(int *)handle;
            int rc = hardware_release(handle);
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                                "jpeg_retired_session_released fd=%d rc=%d", fd, rc);
        }
    }
}

static int deinit_postprocessor(void *processor) {
    int rc = vendor_deinit(processor);
    if (!rc)
        release_retired_hardware(processor);
    return rc;
}

static int init_hardware(void **handle, void *owner, void *event,
                         void *output, void *input) {
    if (owner && handle == (void **)((char *)owner + 0xb4) && *handle) {
        /* IsAvailable holds the encoder mutex. Finish the current
         * hardware lifetime before the probe replaces its handle. */
        int previous = *(int *)*handle;
        forget_hardware(*handle);
        int rc = hardware_release(*handle);
        *handle = NULL;
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                            "jpeg_previous_handle_released fd=%d rc=%d",
                            previous, rc);
    }
    int rc = hardware_init(handle, owner, event, output, input);
    if (rc >= 0 && handle)
        remember_hardware(*handle);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                        "jpeg_hardware_init fd=%d", rc);
    return rc;
}

static int release_hardware(void *handle) {
    int fd = handle ? *(int *)handle : -1;
    forget_hardware(handle);
    int rc = hardware_release(handle);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG,
                        "jpeg_hardware_release fd=%d rc=%d", fd, rc);
    return rc;
}

static void *lookup_codec_symbol(void *handle, const char *name) {
    void *result = codec_lookup(handle, name);
    if (result == (void *)hardware_init && !strcmp(name, "jpege_lib_init"))
        return init_hardware;
    if (result == (void *)hardware_release && !strcmp(name, "jpege_lib_release"))
        return release_hardware;
    return result;
}

static void install_jpeg_lifecycle(void) {
    if (codec_lookup || !jpeg_library)
        return;
    void *init = dlsym(jpeg_library, "jpege_lib_init");
    void *release = dlsym(jpeg_library, "jpege_lib_release");
    Dl_info jpeg = {0}, codec = {0}, binding = {0};
    if (!init || !release || !dladdr(init, &jpeg) ||
        (uintptr_t)init - (uintptr_t)jpeg.dli_fbase != 0x1f4d ||
        (uintptr_t)release - (uintptr_t)jpeg.dli_fbase != 0x1a81) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG_JPEG,
                            "jpeg_lifecycle_abi init=%p release=%p base=%p",
                            init, release, jpeg.dli_fbase);
        return;
    }
    codec_library = dlopen("/vendor/lib/libmmqjpeg_codec.so", RTLD_NOW | RTLD_NOLOAD);
    if (!codec_library)
        codec_library = dlopen("/system/vendor/lib/libmmqjpeg_codec.so", RTLD_NOW | RTLD_NOLOAD);
    if (!codec_library)
        codec_library = dlopen("libmmqjpeg_codec.so", RTLD_NOW | RTLD_NOLOAD);
    if (!codec_library)
        codec_library = dlopen("/system/vendor/lib/libmmqjpeg_codec.so", RTLD_NOW);
    if (!codec_library) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG_JPEG, "jpeg_lifecycle_codec: %s", dlerror());
        return;
    }
    void *symbol = dlsym(codec_library, "_ZN17QImageHW10Encoder11IsAvailableER14QIEncodeParams");
    if (!symbol || !dladdr(symbol, &codec) ||
        (uintptr_t)symbol - (uintptr_t)codec.dli_fbase != 0x185c9) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG_JPEG,
                            "jpeg_lifecycle_codec_abi symbol=%p base=%p", symbol, codec.dli_fbase);
        goto fail;
    }
    void **slot = (void **)((char *)codec.dli_fbase + 0x21f34);
    if (*slot != (void *)dlsym &&
        (!dladdr(*slot, &binding) || !binding.dli_sname || strcmp(binding.dli_sname, "dlsym"))) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG_JPEG,
                            "jpeg_lifecycle_codec_slot entry=%p name=%s", *slot, binding.dli_sname);
        goto fail;
    }
    hardware_init = (HardwareInit)init;
    hardware_release = (HardwareRelease)release;
    codec_lookup = (SymbolLookup)*slot;
    if (!replace_slot(slot, lookup_codec_symbol)) {
        codec_lookup = NULL;
        goto fail;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG_JPEG, "jpeg_lifecycle_hooks_ready");
    return;
fail:
    dlclose(codec_library);
    codec_library = NULL;
}

static int encode(void *encoder, void *data, void *new_session) {
    const char *front = getenv("QUARK_HAL3_FRONT_JPEG_GEOMETRY");
    __atomic_store_n(&front_capture, front && !strcmp(front, "1"), __ATOMIC_RELEASE);
    __atomic_store_n(&front_device, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&front_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&front_encoded_bytes, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&fullres_device, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&fullres_encoded_bytes, 0, __ATOMIC_RELEASE);
    install_jpeg_ioctl();
    install_jpeg_lifecycle();
    if (encode_owner_key_ready)
        pthread_setspecific(encode_owner_key, encoder);
    int rc = vendor_encode(encoder, data, new_session);
    if (encode_owner_key_ready)
        pthread_setspecific(encode_owner_key, NULL);
    return rc;
}

void quark_hal3_install_jpeg_compat(void *vendor) {
    if (!vendor || vendor_encode)
        return;
    Encode original_encode = (Encode)dlsym(vendor,
        "_ZN7qcamera21QCamera3PostProcessor10encodeDataEPNS_24qcamera_hal3_jpeg_data_tERh");
    Complete original_complete = (Complete)dlsym(vendor,
        "_ZN7qcamera18QCamera3PicChannel13jpegEvtHandleE17jpeg_job_status_tjjP16mm_jpeg_output_tPv");
    Dl_info info = {0};
    if (!original_encode || !original_complete ||
        !dladdr(original_complete, &info) ||
        (uintptr_t)original_complete - (uintptr_t)info.dli_fbase != 0x369f1)
        return;
    void **encode_slot = (void **)((char *)info.dli_fbase + 0x7c124);
    void **complete_slot = (void **)((char *)info.dli_fbase + 0x7b6ec);
    if (*encode_slot != (void *)original_encode || *complete_slot != (void *)original_complete)
        return;

    jpeg_output_pointer = dlsym(vendor, "_ZNK7qcamera21QCamera3GrallocMemory6getPtrEi");
    jpeg_output_size = dlsym(vendor, "_ZNK7qcamera14QCamera3Memory7getSizeEi");
    if (!jpeg_output_pointer || !jpeg_output_size ||
        (uintptr_t)jpeg_output_pointer - (uintptr_t)info.dli_fbase != 0x3467d ||
        (uintptr_t)jpeg_output_size - (uintptr_t)info.dli_fbase != 0x34819)
        return;
    vendor_complete = original_complete;
    if (!replace_slot(complete_slot, jpeg_complete))
        return;
    vendor_encode = original_encode;
    if (!replace_slot(encode_slot, encode)) {
        replace_slot(complete_slot, original_complete);
        vendor_encode = NULL;
        return;
    }
    PostprocDeinit deinit = (PostprocDeinit)dlsym(vendor,
        "_ZN7qcamera21QCamera3PostProcessor6deinitEv");
    void **deinit_slot = (void **)((char *)info.dli_fbase + 0x7c04c);
    if (deinit && (uintptr_t)deinit - (uintptr_t)info.dli_fbase == 0x37e7d &&
        *deinit_slot == (void *)deinit && !pthread_key_create(&encode_owner_key, NULL)) {
        vendor_deinit = deinit;
        encode_owner_key_ready = replace_slot(deinit_slot, deinit_postprocessor);
        if (!encode_owner_key_ready)
            pthread_key_delete(encode_owner_key);
    }
    install_still_metadata(vendor, info.dli_fbase);
}
