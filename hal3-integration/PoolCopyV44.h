#pragma once
#include "FullHd60LumaExposure.h"
#include <hardware/camera3.h>
#include "JpegOrientation.h"
#include <hardware/gralloc.h>
#include <ui/GraphicBuffer.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <algorithm>
#include <sys/system_properties.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
// Diagnostic only: compare every active Y, Cb and Cr sample after copy.
// Padding is not image data and is deliberately excluded. No pixels are saved.
inline bool quark_yuv_identical_v62(const android_ycbcr& a,const android_ycbcr& b,
        unsigned width,unsigned height) {
    if(!width || !height || width>5248 || height>3936 || width%2 || height%2)return false;
    auto valid=[&](const android_ycbcr& p) {
        return p.y && p.cb && p.cr && p.ystride>=width &&
            p.chroma_step>=1 && p.chroma_step<=4 &&
            p.cstride>=(width/2-1)*p.chroma_step+1;
    };
    if(!valid(a)||!valid(b))return false;
    for(unsigned row=0;row<height;++row)
        if(std::memcmp(static_cast<const unsigned char*>(a.y)+row*a.ystride,
                static_cast<const unsigned char*>(b.y)+row*b.ystride,width)!=0)return false;
    for(unsigned row=0;row<height/2;++row)for(unsigned col=0;col<width/2;++col) {
        const size_t x=row*a.cstride+col*a.chroma_step,y=row*b.cstride+col*b.chroma_step;
        if(static_cast<const unsigned char*>(a.cb)[x]!=static_cast<const unsigned char*>(b.cb)[y] ||
                static_cast<const unsigned char*>(a.cr)[x]!=static_cast<const unsigned char*>(b.cr)[y])return false;
    }
    return true;
}
struct QuarkYuvPlaneAudit {
    unsigned min = 255;
    unsigned max = 0;
    unsigned mean = 0;
    uint32_t hash = 2166136261u;
    unsigned rowJump = 0;
    unsigned columnJump = 0;
};

inline QuarkYuvPlaneAudit quark_audit_yuv_plane(const void* address, size_t stride,
        size_t step, unsigned width, unsigned height) {
    constexpr unsigned kGrid = 16;
    constexpr unsigned kCrossSection = 8;
    const auto* bytes = static_cast<const uint8_t*>(address);
    auto pixel = [&](unsigned x, unsigned y) {
        return static_cast<unsigned>(bytes[y * stride + x * step]);
    };
    QuarkYuvPlaneAudit audit;
    unsigned sum = 0;
    for (unsigned j = 0; j < kGrid; ++j) {
        for (unsigned i = 0; i < kGrid; ++i) {
            const unsigned value = pixel((2 * i + 1) * width / (2 * kGrid),
                    (2 * j + 1) * height / (2 * kGrid));
            audit.min = std::min(audit.min, value);
            audit.max = std::max(audit.max, value);
            audit.hash = (audit.hash ^ value) * 16777619u;
            sum += value;
        }
    }
    audit.mean = sum / (kGrid * kGrid);

    // Walk all rows and columns with sparse cross-sections to catch narrow bands.
    auto maxJump = [&](bool rows) {
        const unsigned lines = rows ? height : width;
        const unsigned across = rows ? width : height;
        unsigned previous = 0;
        unsigned maximum = 0;
        for (unsigned line = 0; line < lines; ++line) {
            unsigned current = 0;
            for (unsigned k = 0; k < kCrossSection; ++k) {
                const unsigned position = (2 * k + 1) * across / (2 * kCrossSection);
                current += rows ? pixel(position, line) : pixel(line, position);
            }
            if (line != 0) {
                maximum = std::max(maximum,
                        current > previous ? current - previous : previous - current);
            }
            previous = current;
        }
        return maximum / kCrossSection;
    };
    audit.rowJump = maxJump(true);
    audit.columnJump = maxJump(false);
    return audit;
}

inline void quark_audit_yuv(unsigned frame, const char* stage, const android_ycbcr& p,
        unsigned width, unsigned height) {
    const auto y = quark_audit_yuv_plane(p.y, p.ystride, 1, width, height);
    const auto u = quark_audit_yuv_plane(p.cb, p.cstride, p.chroma_step, width / 2, height / 2);
    const auto v = quark_audit_yuv_plane(p.cr, p.cstride, p.chroma_step, width / 2, height / 2);
    ALOGI("quark_yuv_copy_audit frame=%u stage=%s size=%ux%u "
          "y=%u/%u/%u/%08x/%u/%u u=%u/%u/%u/%08x/%u/%u v=%u/%u/%u/%08x/%u/%u "
          "layout=%zu/%zu/%zu",
          frame, stage, width, height, y.min, y.max, y.mean, y.hash, y.rowJump, y.columnJump,
          u.min, u.max, u.mean, u.hash, u.rowJump, u.columnJump,
          v.min, v.max, v.mean, v.hash, v.rowJump, v.columnJump, p.ystride,
          p.cstride, p.chroma_step);
}

inline bool quark_copy_yuv_v40(buffer_handle_t source, buffer_handle_t target,
        unsigned width, unsigned height, uint32_t frame_number = UINT32_MAX,
        const android_ycbcr* locked_input = nullptr, bool paired_hd60 = false,
        unsigned* exposure_luma = nullptr) {
    if (!source || !target || !width || !height || width > 5248 || height > 3936 ||
            width % 2 || height % 2 || source == target) return false;
    static std::atomic<unsigned> pixel_audit_sequence{0};
    const unsigned pixel_audit_frame = paired_hd60 ? UINT32_MAX :
            pixel_audit_sequence.fetch_add(1);
    const char* audit_flag=std::getenv("QUARK_HAL3_PIXEL_AUDIT_TEST");
    const bool audit=(audit_flag && std::strcmp(audit_flag,"1")==0) ||
            pixel_audit_frame < 3;
    static const bool sample_preview = [] {
        char value[PROP_VALUE_MAX] = {};
        return __system_property_get("debug.quark.hal3.audit", value) == 1 && value[0] == '1';
    }();
    const bool sample = sample_preview && width == 1440 && height == 1080 &&
            (pixel_audit_frame == 12 || pixel_audit_frame == 36 ||
             pixel_audit_frame == 72 || pixel_audit_frame == 108);
    auto& mapper = android::GraphicBufferMapper::get();
    android_ycbcr input{}, output{};
    const android::Rect bounds(width, height);
    const int source_lock = locked_input ? 0 :
            mapper.lockYCbCr(source, GRALLOC_USAGE_SW_READ_OFTEN, bounds, &input);
    if (locked_input) input = *locked_input;
    if (source_lock != 0) {
        if (sample) ALOGW("quark_yuv_copy_audit frame=%u source_lock=%d", frame_number, source_lock);
        return false;
    }
    bool sample_target = sample;
    int target_lock = mapper.lockYCbCr(target, GRALLOC_USAGE_SW_WRITE_OFTEN |
            ((audit || sample) ? GRALLOC_USAGE_SW_READ_OFTEN : 0), bounds, &output);
    if (target_lock != 0 && sample && !audit) {
        ALOGW("quark_yuv_copy_audit frame=%u destination_read_lock=%d", frame_number, target_lock);
        sample_target = false;
        target_lock = mapper.lockYCbCr(target, GRALLOC_USAGE_SW_WRITE_OFTEN, bounds, &output);
    }
    if (target_lock != 0) {
        if (!locked_input) mapper.unlock(source);
        return false;
    }
    auto valid = [&](const android_ycbcr& plane) {
        return plane.y && plane.cb && plane.cr && plane.ystride >= width &&
                plane.chroma_step > 0 && plane.chroma_step <= 4 &&
                plane.cstride >= (width / 2 - 1) * plane.chroma_step + 1;
    };
    const bool ok = valid(input) && valid(output);
    if (ok && exposure_luma)
        *exposure_luma = quark_fullhd60_ae::sample_luma(
                static_cast<const uint8_t*>(input.y), input.ystride, width, height);
    if (sample && valid(input)) quark_audit_yuv(frame_number, "source", input, width, height);
    static std::atomic<unsigned> yuv_layout_trace_v227{0};
    const unsigned yuv_layout_index_v227 =
            yuv_layout_trace_v227.fetch_add(1);
    if (yuv_layout_index_v227 < 32) {
        ALOGI(
                "yuv_layout_v228 index=%u size=%ux%u "
                "src_ystride=%zu src_cstride=%zu src_step=%zu "
                "src_cb_off=%lld src_cr_off=%lld "
                "dst_ystride=%zu dst_cstride=%zu dst_step=%zu "
                "dst_cb_off=%lld dst_cr_off=%lld "
                "src_alloc=%d src_w=%d src_h=%d "
                "dst_alloc=%d dst_w=%d dst_h=%d ok=%d\\n",
                yuv_layout_index_v227, width, height,
                input.ystride, input.cstride, input.chroma_step,
                static_cast<long long>(
                        reinterpret_cast<intptr_t>(input.cb) -
                        reinterpret_cast<intptr_t>(input.y)),
                static_cast<long long>(
                        reinterpret_cast<intptr_t>(input.cr) -
                        reinterpret_cast<intptr_t>(input.y)),
                output.ystride, output.cstride, output.chroma_step,
                static_cast<long long>(
                        reinterpret_cast<intptr_t>(output.cb) -
                        reinterpret_cast<intptr_t>(output.y)),
                static_cast<long long>(
                        reinterpret_cast<intptr_t>(output.cr) -
                        reinterpret_cast<intptr_t>(output.y)),
                source->data[4], source->data[11], source->data[12],
                target->data[4], target->data[11], target->data[12],
                ok);
    }
    if (ok) {
        for (unsigned row = 0; row < height; ++row)
            std::memcpy(static_cast<unsigned char*>(output.y) + row * output.ystride,
                    static_cast<const unsigned char*>(input.y) + row * input.ystride, width);
        const uintptr_t in_cb = reinterpret_cast<uintptr_t>(input.cb);
        const uintptr_t in_cr = reinterpret_cast<uintptr_t>(input.cr);
        const uintptr_t out_cb = reinterpret_cast<uintptr_t>(output.cb);
        const uintptr_t out_cr = reinterpret_cast<uintptr_t>(output.cr);
        const bool in_uv = in_cr == in_cb + 1, in_vu = in_cb == in_cr + 1;
        const bool out_uv = out_cr == out_cb + 1, out_vu = out_cb == out_cr + 1;
        if (input.chroma_step == 2 && output.chroma_step == 2 &&
                input.cstride >= width && output.cstride >= width &&
                (in_uv || in_vu) && (out_uv || out_vu)) {
            const auto* source_chroma = static_cast<const unsigned char*>(
                    in_uv ? input.cb : input.cr);
            auto* target_chroma = static_cast<unsigned char*>(
                    out_uv ? output.cb : output.cr);
            for (unsigned row = 0; row < height / 2; ++row) {
                const auto* src = source_chroma + row * input.cstride;
                auto* dst = target_chroma + row * output.cstride;
                if (in_uv == out_uv) std::memcpy(dst, src, width);
                else {
                    unsigned byte = 0;
#if defined(__ARM_NEON)
                    for (; byte + 16 <= width; byte += 16)
                        vst1q_u8(dst + byte, vrev16q_u8(vld1q_u8(src + byte)));
#endif
                    for (; byte < width; byte += 2) {
                        dst[byte] = src[byte + 1];
                        dst[byte + 1] = src[byte];
                    }
                }
            }
        } else if (input.chroma_step == 1 && output.chroma_step == 1) {
            for (unsigned row = 0; row < height / 2; ++row) {
                std::memcpy(static_cast<unsigned char*>(output.cb) + row * output.cstride,
                        static_cast<const unsigned char*>(input.cb) + row * input.cstride,
                        width / 2);
                std::memcpy(static_cast<unsigned char*>(output.cr) + row * output.cstride,
                        static_cast<const unsigned char*>(input.cr) + row * input.cstride,
                        width / 2);
            }
        } else {
            for (unsigned row = 0; row < height / 2; ++row) {
                for (unsigned col = 0; col < width / 2; ++col) {
                    const size_t in = row * input.cstride + col * input.chroma_step;
                    const size_t out = row * output.cstride + col * output.chroma_step;
                    static_cast<unsigned char*>(output.cb)[out] =
                            static_cast<const unsigned char*>(input.cb)[in];
                    static_cast<unsigned char*>(output.cr)[out] =
                            static_cast<const unsigned char*>(input.cr)[in];
                }
            }
        }
    }
    if (sample_target && ok) quark_audit_yuv(frame_number, "destination", output, width, height);
    const bool identical = !audit ||
            (ok && quark_yuv_identical_v62(input, output, width, height));
    if (audit) std::printf(
        "pixel_audit_v151 frame=%u width=%u height=%u identical=%d "
        "src_ystride=%zu src_cstride=%zu src_step=%zu src_uv=%d "
        "dst_ystride=%zu dst_cstride=%zu dst_step=%zu dst_uv=%d\n",
        pixel_audit_frame, width, height, ok && identical,
        static_cast<size_t>(input.ystride), static_cast<size_t>(input.cstride),
        static_cast<size_t>(input.chroma_step),
        reinterpret_cast<uintptr_t>(input.cr) == reinterpret_cast<uintptr_t>(input.cb) + 1,
        static_cast<size_t>(output.ystride), static_cast<size_t>(output.cstride),
        static_cast<size_t>(output.chroma_step),
        reinterpret_cast<uintptr_t>(output.cr) == reinterpret_cast<uintptr_t>(output.cb) + 1);
    const int target_unlock = mapper.unlock(target);
    const int source_unlock = locked_input ? 0 : mapper.unlock(source);
    return ok && identical && target_unlock == 0 && source_unlock == 0;
}

inline bool quark_copy_blob_v42(const android::sp<android::GraphicBuffer>& source,
        const android::sp<android::GraphicBuffer>& target, int orientation) {
    const auto handle=source->handle;
    if (!handle || handle->numFds!=2 || handle->numInts!=12 || handle->data[2]!=0x676d736d) return false;
    const int allocation=handle->data[4];
    if (allocation<=0 || allocation>64*1024*1024) return false;
    void* input=nullptr;void* output=nullptr;
    const bool in_locked=source->lock(GRALLOC_USAGE_SW_READ_RARELY,&input)==0;
    const bool out_locked=target->lock(GRALLOC_USAGE_SW_WRITE_OFTEN,&output)==0;
    bool ok=in_locked && out_locked && input && output;
    size_t bytes=0;
    if (ok) {
        const size_t capacities[]={source->getWidth(),static_cast<size_t>(handle->data[11]),static_cast<size_t>(allocation)};
        for (size_t capacity:capacities) {
            if (capacity<sizeof(camera3_jpeg_blob_t) || capacity>static_cast<size_t>(allocation)) continue;
            camera3_jpeg_blob_t footer{};
            std::memcpy(&footer,static_cast<const unsigned char*>(input)+capacity-sizeof(footer),sizeof(footer));
            if (footer.jpeg_blob_id==CAMERA3_JPEG_BLOB_ID && footer.jpeg_size>=4 &&
                    footer.jpeg_size<=capacity-sizeof(footer)) {
                const auto* data=static_cast<const unsigned char*>(input);
                if (data[0]==0xff && data[1]==0xd8 && data[footer.jpeg_size-2]==0xff && data[footer.jpeg_size-1]==0xd9) {
                    bytes=footer.jpeg_size;break;
                }
            }
        }
        const size_t destination_capacity=target->getWidth();
        ok=bytes>0 && destination_capacity>=bytes+sizeof(camera3_jpeg_blob_t);
        if (ok) {
            std::memcpy(output,input,bytes);
            auto* data=static_cast<unsigned char*>(output);
            camera3_jpeg_blob_t footer{};
            if (!quark_jpeg::setOrientation(data,bytes,destination_capacity-sizeof(footer),orientation))
                std::printf("quark_jpeg_orientation unchanged angle=%d\n",orientation);
            footer.jpeg_blob_id=CAMERA3_JPEG_BLOB_ID;
            footer.jpeg_size=bytes;
            std::memcpy(data+destination_capacity-sizeof(footer),&footer,sizeof(footer));
        }
    }
    if (out_locked) ok=(target->unlock()==0)&&ok;
    if (in_locked) ok=(source->unlock()==0)&&ok;
    std::printf("client_blob_v42 bytes=%zu good=%d\n",bytes,ok);
    return ok;
}
