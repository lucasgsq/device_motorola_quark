#pragma once

#include "FrontVideoScope.h"

#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <link.h>

namespace quark_hd60 {

constexpr unsigned kOperationMode = 0x8001;
constexpr uintptr_t kMarkerOffset = 0x78e98;
constexpr uintptr_t kStateOffset = 0x7d244;

using ConfigureStreams = int (*)(const camera3_device_t*, camera3_stream_configuration_t*);

inline unsigned* queueState(ConfigureStreams configure_streams) {
    if (!configure_streams) return nullptr;

    struct Layout {
        uintptr_t entry;
        unsigned* state = nullptr;
    } layout{reinterpret_cast<uintptr_t>(configure_streams) & ~uintptr_t{1}};
    dl_iterate_phdr([](dl_phdr_info* image, size_t, void* argument) {
        auto& layout = *static_cast<Layout*>(argument);
        const uintptr_t base = image->dlpi_addr;
        if (layout.entry < base) return 0;
        const uintptr_t entry_offset = layout.entry - base;
        bool owns_entry = false;
        bool has_marker = false;
        bool has_state = false;
        bool state_in_relro = false;
        for (unsigned i = 0; i < image->dlpi_phnum; ++i) {
            const auto& segment = image->dlpi_phdr[i];
            const auto contains = [&segment](uintptr_t offset, size_t bytes) {
                return offset >= segment.p_vaddr && bytes <= segment.p_memsz &&
                        offset - segment.p_vaddr <= segment.p_memsz - bytes;
            };
            if (segment.p_type == PT_GNU_RELRO) {
                state_in_relro |= contains(kStateOffset, sizeof(unsigned));
                continue;
            }
            if (segment.p_type != PT_LOAD) continue;
            if ((segment.p_flags & (PF_R | PF_X)) == (PF_R | PF_X)) {
                owns_entry |= contains(entry_offset, 1);
                has_marker |= contains(kMarkerOffset, sizeof("QHD60V1"));
            }
            if (segment.p_flags & PF_W)
                has_state |= contains(kStateOffset, sizeof(unsigned));
        }
        if (!owns_entry) return 0;
        if (has_marker && has_state && !state_in_relro &&
                std::memcmp(reinterpret_cast<const void*>(base + kMarkerOffset),
                            "QHD60V1", sizeof("QHD60V1")) == 0)
            layout.state = reinterpret_cast<unsigned*>(base + kStateOffset);
        return 1;
    }, &layout);
    return layout.state;
}

class Scope {
public:
    Scope() = default;
    Scope(bool enabled, ConfigureStreams configure_streams, unsigned queue = 1) : signal_(enabled, QUARK_HD60_SCOPE) {
        if (!signal_.active()) return;
        state_ = queueState(configure_streams);
        if (state_)
            __atomic_store_n(state_, queue, __ATOMIC_RELEASE);
        else
            signal_.reset();
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope() { reset(); }

    bool active() const { return state_ != nullptr; }

    void swap(Scope& other) {
        signal_.swap(other.signal_);
        auto* old = state_;
        state_ = other.state_;
        other.state_ = old;
    }

    void reset() {
        if (state_) __atomic_store_n(state_, 0u, __ATOMIC_RELEASE);
        state_ = nullptr;
        signal_.reset();
    }

private:
    quark_front_scope::Signal signal_;
    unsigned* state_ = nullptr;
};

}  // namespace quark_hd60
