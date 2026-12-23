#pragma once

#include <android/log.h>
#include <hardware/camera3.h>
#include <hardware/gralloc.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>

#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <memory>
#include <algorithm>
#include <jpeglib.h>

namespace quark_uhd_jpeg {
constexpr unsigned kWidth = 3840;
constexpr unsigned kHeight = 2160;
constexpr unsigned kFullHdWidth = 1920;
constexpr unsigned kFullHdHeight = 1080;

inline bool supported_size(unsigned width, unsigned height) {
    return (width == kWidth && height == kHeight) ||
            (width == kFullHdWidth && height == kFullHdHeight);
}

struct Encoder {
    jpeg_compress_struct jpeg{};
    jpeg_error_mgr errors{};
    jpeg_destination_mgr destination{};
    std::jmp_buf failure;
    unsigned char* output = nullptr;
    size_t capacity = 0;
    unsigned char cb[8][kWidth / 2];
    unsigned char cr[8][kWidth / 2];
};

inline size_t encode(const android_ycbcr& yuv, unsigned width, unsigned height,
                     unsigned char* output, size_t capacity, int quality, int orientation) {
    if (!supported_size(width, height) || !yuv.y || !yuv.cb || !yuv.cr || yuv.ystride < width ||
            yuv.chroma_step < 1 || yuv.chroma_step > 4 ||
            yuv.cstride < (width / 2 - 1) * yuv.chroma_step + 1)
        return 0;

    // Keep libjpeg state outside the stack frame affected by longjmp.
    auto* encoder = new (std::nothrow) Encoder{};
    if (!encoder) return 0;
    encoder->output = output;
    encoder->capacity = capacity;
    encoder->jpeg.err = jpeg_std_error(&encoder->errors);
    encoder->jpeg.client_data = encoder;
    encoder->errors.error_exit = [](j_common_ptr common) {
        auto* state = static_cast<Encoder*>(common->client_data);
        std::longjmp(state->failure, 1);
    };
    if (setjmp(encoder->failure)) {
        jpeg_destroy_compress(&encoder->jpeg);
        delete encoder;
        return 0;
    }
    jpeg_create_compress(&encoder->jpeg);
    encoder->destination.init_destination = [](j_compress_ptr jpeg) {
        auto* state = static_cast<Encoder*>(jpeg->client_data);
        jpeg->dest->next_output_byte = state->output;
        jpeg->dest->free_in_buffer = state->capacity;
    };
    encoder->destination.empty_output_buffer = [](j_compress_ptr jpeg) -> boolean {
        std::longjmp(static_cast<Encoder*>(jpeg->client_data)->failure, 1);
    };
    encoder->destination.term_destination = [](j_compress_ptr) {};
    auto& jpeg = encoder->jpeg;
    jpeg.dest = &encoder->destination;
    jpeg.image_width = width;
    jpeg.image_height = height;
    jpeg.input_components = 3;
    jpeg.in_color_space = JCS_YCbCr;
    jpeg_set_defaults(&jpeg);
    jpeg.comp_info[0].h_samp_factor = 2;
    jpeg.comp_info[0].v_samp_factor = 2;
    jpeg.comp_info[1].h_samp_factor = jpeg.comp_info[1].v_samp_factor = 1;
    jpeg.comp_info[2].h_samp_factor = jpeg.comp_info[2].v_samp_factor = 1;
    jpeg.raw_data_in = TRUE;
    jpeg_set_quality(&jpeg, quality, TRUE);
    jpeg_start_compress(&jpeg, TRUE);

    unsigned char exif[] = {
        'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0,
        1, 0, 0x12, 1, 3, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
    };
    switch (orientation) {
        case 90: exif[24] = 6; break;
        case 180: exif[24] = 3; break;
        case 270: exif[24] = 8; break;
    }
    jpeg_write_marker(&jpeg, JPEG_APP0 + 1, exif, sizeof(exif));

    for (unsigned y = 0; y < height; y += 16) {
        JSAMPROW luma[16], blue[8], red[8];
        for (unsigned row = 0; row < 16; ++row)
            luma[row] = static_cast<unsigned char*>(yuv.y) + std::min(y + row, height - 1) * yuv.ystride;
        for (unsigned row = 0; row < 8; ++row) {
            const auto* cb = static_cast<const unsigned char*>(yuv.cb) +
                    std::min(y / 2 + row, height / 2 - 1) * yuv.cstride;
            const auto* cr = static_cast<const unsigned char*>(yuv.cr) +
                    std::min(y / 2 + row, height / 2 - 1) * yuv.cstride;
            blue[row] = encoder->cb[row];
            red[row] = encoder->cr[row];
            for (unsigned x = 0; x < width / 2; ++x) {
                blue[row][x] = cb[x * yuv.chroma_step];
                red[row][x] = cr[x * yuv.chroma_step];
            }
        }
        JSAMPARRAY planes[] = {luma, blue, red};
        if (jpeg_write_raw_data(&jpeg, planes, 16) != 16) {
            jpeg_destroy_compress(&jpeg);
            delete encoder;
            return 0;
        }
    }
    jpeg_finish_compress(&jpeg);
    const size_t size = capacity - jpeg.dest->free_in_buffer;
    jpeg_destroy_compress(&jpeg);
    delete encoder;
    return size;
}

struct Pixels {
    std::unique_ptr<unsigned char[]> bytes;
    android_ycbcr yuv{};
    unsigned width = 0;
    unsigned height = 0;
};

inline std::shared_ptr<Pixels> stage(buffer_handle_t source, unsigned width, unsigned height) {
    if (!supported_size(width, height)) return nullptr;
    const size_t luma_size = static_cast<size_t>(width) * height;
    auto frame = std::make_shared<Pixels>();
    frame->width = width;
    frame->height = height;
    frame->bytes.reset(new (std::nothrow) unsigned char[luma_size + luma_size / 2]);
    if (!frame->bytes) return nullptr;

    auto& mapper = android::GraphicBufferMapper::get();
    android_ycbcr input{};
    if (mapper.lockYCbCr(source, GRALLOC_USAGE_SW_READ_OFTEN,
                        android::Rect(width, height), &input) != 0)
        return nullptr;
    const bool valid = input.y && input.cb && input.cr && input.ystride >= width &&
            input.chroma_step >= 1 && input.chroma_step <= 4 &&
            input.cstride >= (width / 2 - 1) * input.chroma_step + 1;
    if (valid) {
        auto* y = frame->bytes.get();
        auto* chroma = y + luma_size;
        const auto* cb = static_cast<const unsigned char*>(input.cb);
        const auto* cr = static_cast<const unsigned char*>(input.cr);
        const uintptr_t cb_addr = reinterpret_cast<uintptr_t>(cb);
        const uintptr_t cr_addr = reinterpret_cast<uintptr_t>(cr);
        const bool interleaved = input.chroma_step == 2 && input.cstride >= width &&
                (cb_addr + 1 == cr_addr || cr_addr + 1 == cb_addr);
        const bool cr_first = interleaved && cr_addr < cb_addr;
        frame->yuv.y = y;
        frame->yuv.cb = chroma + (cr_first ? 1 : 0);
        frame->yuv.cr = chroma + (cr_first ? 0 : 1);
        frame->yuv.ystride = frame->yuv.cstride = width;
        frame->yuv.chroma_step = 2;
        for (unsigned row = 0; row < height; ++row)
            std::memcpy(y + row * width,
                        static_cast<const unsigned char*>(input.y) + row * input.ystride,
                        width);
        for (unsigned row = 0; row < height / 2; ++row) {
            auto* dst = chroma + row * width;
            const size_t offset = row * input.cstride;
            if (interleaved) {
                std::memcpy(dst, (cr_first ? cr : cb) + offset, width);
            } else {
                for (unsigned col = 0; col < width / 2; ++col) {
                    dst[2 * col] = cb[offset + col * input.chroma_step];
                    dst[2 * col + 1] = cr[offset + col * input.chroma_step];
                }
            }
        }
    }
    if (mapper.unlock(source) != 0 || !valid) return nullptr;
    return frame;
}

inline bool copy(const Pixels& frame, buffer_handle_t target, unsigned capacity,
                 int quality, int orientation) {
    if (capacity <= sizeof(camera3_jpeg_blob_t)) return false;
    auto& mapper = android::GraphicBufferMapper::get();
    void* destination = nullptr;
    if (mapper.lock(target, GRALLOC_USAGE_SW_WRITE_OFTEN,
                    android::Rect(capacity, 1u), &destination) != 0)
        return false;
    size_t size = 0;
    if (destination) {
        auto* bytes = static_cast<unsigned char*>(destination);
        camera3_jpeg_blob_t info{};
        unsigned char* footer = bytes + capacity - sizeof(info);
        std::memset(footer, 0, sizeof(info));
        size = encode(frame.yuv, frame.width, frame.height, bytes,
                capacity - sizeof(info), quality, orientation);
        if (size) {
            info.jpeg_blob_id = CAMERA3_JPEG_BLOB_ID;
            info.jpeg_size = size;
            std::memcpy(footer, &info, sizeof(info));
        }
    }
    return mapper.unlock(target) == 0 && size != 0;
}
} // namespace quark_uhd_jpeg
