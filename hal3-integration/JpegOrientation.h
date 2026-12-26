#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace quark_jpeg {
inline uint32_t read(const unsigned char* data, unsigned size, bool little) {
    uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value = (value << 8) | data[little ? size - 1 - i : i];
    return value;
}

inline void write(unsigned char* data, uint32_t value, unsigned size, bool little) {
    for (unsigned i = 0; i < size; ++i) {
        data[little ? i : size - 1 - i] = static_cast<unsigned char>(value);
        value >>= 8;
    }
}

inline bool setOrientation(unsigned char* jpeg, size_t& size, size_t capacity, int degrees) {
    uint16_t orientation;
    switch (degrees) {
        case 90: orientation = 6; break;
        case 180: orientation = 3; break;
        case 270: orientation = 8; break;
        default: return true;
    }
    if (size > capacity || size < 4 || jpeg[0] != 0xff || jpeg[1] != 0xd8) return false;
    size_t pos = 2;
    while (size - pos >= 4 && jpeg[pos] == 0xff) {
        const unsigned marker = jpeg[pos + 1];
        if (marker == 0xda || marker == 0xd9) break;
        const size_t length = read(jpeg + pos + 2, 2, false);
        if (length < 2 || length > size - pos - 2) return false;
        const size_t end = pos + 2 + length;
        if (marker != 0xe1 || length < 16 || std::memcmp(jpeg + pos + 4, "Exif\0\0", 6)) {
            pos = end;
            continue;
        }
        auto* tiff = jpeg + pos + 10;
        const size_t tiffSize = length - 8;
        const bool little = tiff[0] == 'I' && tiff[1] == 'I';
        if ((!little && (tiff[0] != 'M' || tiff[1] != 'M')) ||
                read(tiff + 2, 2, little) != 42) return false;
        const size_t ifd = read(tiff + 4, 4, little);
        if (ifd < 8 || ifd > tiffSize || tiffSize - ifd < 6) return false;
        const unsigned entries = read(tiff + ifd, 2, little);
        if (entries > (tiffSize - ifd - 6) / 12) return false;
        auto* table = tiff + ifd + 2;
        unsigned insert = entries;
        for (unsigned i = 0; i < entries; ++i) {
            auto* entry = table + i * 12;
            const unsigned tag = read(entry, 2, little);
            if (tag == 0x112) {
                if (read(entry + 2, 2, little) != 3 || read(entry + 4, 4, little) != 1)
                    return false;
                write(entry + 8, orientation, 2, little);
                return true;
            }
            if (tag > 0x112 && insert == entries) insert = i;
        }
        // Append IFD0 inside APP1 so other TIFF entry offsets remain valid.
        const size_t padding = tiffSize % 2;
        const size_t growth = padding + 6 + (entries + 1) * 12;
        if (growth > capacity - size || growth > 0xffff - length) return false;
        std::memmove(jpeg + end + growth, jpeg + end, size - end);
        if (padding) jpeg[end] = 0;
        auto* replacement = jpeg + end + padding;
        write(replacement, entries + 1, 2, little);
        std::memcpy(replacement + 2, table, insert * 12);
        auto* entry = replacement + 2 + insert * 12;
        write(entry, 0x112, 2, little);
        write(entry + 2, 3, 2, little);
        write(entry + 4, 1, 4, little);
        write(entry + 8, orientation, 2, little);
        write(entry + 10, 0, 2, little);
        std::memcpy(entry + 12, table + insert * 12, (entries - insert) * 12 + 4);
        write(tiff + 4, tiffSize + padding, 4, little);
        write(jpeg + pos + 2, length + growth, 2, false);
        size += growth;
        return true;
    }
    unsigned char exif[] = {
        0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
        'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 1, 3, 0,
        1, 0, 0, 0, static_cast<unsigned char>(orientation), 0, 0, 0, 0, 0, 0, 0,
    };
    if (sizeof(exif) > capacity - size) return false;
    std::memmove(jpeg + 2 + sizeof(exif), jpeg + 2, size - 2);
    std::memcpy(jpeg + 2, exif, sizeof(exif));
    size += sizeof(exif);
    return true;
}
} // namespace quark_jpeg
