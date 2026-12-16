/* Qualcomm WDS Create Profile request used by Quark's QDP client. */
#include <stddef.h>
#include <stdint.h>

size_t quark_ims_request_pco(const uint8_t *request, size_t length,
                             uint8_t *output, size_t capacity) {
    unsigned seen = 0;
    if (!request || !output || capacity < length || capacity - length < 4)
        return 0;

    for (size_t i = 0; i < length;) {
        if (length - i < 3) return 0;
        unsigned type = request[i];
        size_t size = request[i + 1] | ((size_t)request[i + 2] << 8);
        i += 3;
        if (size > length - i) return 0;

        unsigned flag;
        switch (type) {
        case 0x01:
            if (size != 1 || request[i] != 0) return 0;
            flag = 1;
            break;
        case 0x10:
            if (size != 11) return 0;
            for (size_t j = 0; j < size; ++j)
                if (request[i + j] != (uint8_t)"qdp_profile"[j]) return 0;
            flag = 2;
            break;
        case 0x11:
            if (size != 1 || request[i] != 3) return 0;
            flag = 4;
            break;
        case 0x14:
            if (size != 3 || request[i] != 'i' ||
                request[i + 1] != 'm' || request[i + 2] != 's') return 0;
            flag = 8;
            break;
        case 0x8f:
            if (size != 1 || request[i] != 0) return 0;
            flag = 16;
            break;
        default:
            return 0;
        }
        if (seen & flag) return 0;
        seen |= flag;
        i += size;
    }

    if (seen != 31) return 0;
    for (size_t i = 0; i < length; ++i) output[i] = request[i];
    output[length] = 0x1f;
    output[length + 1] = 1;
    output[length + 2] = 0;
    output[length + 3] = 1;
    return length + 4;
}
