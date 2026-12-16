#include "quark_ims_pcscf.h"

extern int memcmp(const void *, const void *, size_t);

static uint32_t read_wds_u32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static int valid_ipv6(const uint8_t address[QUARK_IPV6_SIZE]) {
    static const uint8_t unspecified[QUARK_IPV6_SIZE];
    return address[0] != 0xff && memcmp(address, unspecified, sizeof(unspecified));
}

static int read_servers(struct QuarkImsPcscf *value, unsigned tag,
                        const uint8_t *field, size_t size) {
    unsigned width = tag == 0x23 ? 4 : QUARK_IPV6_SIZE;
    if (size < 1 || size != 1 + width * field[0] || field[0] > QUARK_PCSCF_MAX)
        return 0;
    for (unsigned i = 0; i < field[0]; ++i) {
        const uint8_t *server = field + 1 + width * i;
        int duplicate = 0;
        if (tag == 0x23) {
            uint32_t address = read_wds_u32(server);
            if (!address) return 0;
            for (unsigned j = 0; j < value->count; ++j)
                duplicate |= value->servers[j] == address;
            if (!duplicate) value->servers[value->count++] = address;
        } else {
            if (!valid_ipv6(server)) return 0;
            for (unsigned j = 0; j < value->count_ipv6; ++j)
                duplicate |= !memcmp(value->servers_ipv6[j], server, QUARK_IPV6_SIZE);
            if (!duplicate) {
                for (unsigned j = 0; j < QUARK_IPV6_SIZE; ++j)
                    value->servers_ipv6[value->count_ipv6][j] = server[j];
                ++value->count_ipv6;
            }
        }
    }
    return 1;
}

int quark_ims_pcscf_parse(const uint8_t *data, size_t length,
                          struct QuarkImsPcscf *result) {
    struct QuarkImsPcscf value = {0};
    uint64_t seen = 0;
    if (!data || !result) return 0;

    for (size_t i = 0; i < length;) {
        if (length - i < 3) return 0;
        unsigned tag = data[i];
        size_t size = data[i + 1] | (size_t)data[i + 2] << 8;
        i += 3;
        if (size > length - i) return 0;
        const uint8_t *field = data + i;
        i += size;
        if (tag != 0x14 && tag != 0x1e && tag != 0x23 && tag != 0x25 && tag != 0x2e)
            continue;
        uint64_t bit = UINT64_C(1) << tag;
        if (seen & bit) return 0;
        seen |= bit;
        switch (tag) {
        case 0x14:
            if (size != 3 || memcmp(field, "ims", 3)) return 0;
            break;
        case 0x1e:
            if (size != 4) return 0;
            value.local_ipv4 = read_wds_u32(field);
            break;
        case 0x25:
            if (size != QUARK_IPV6_SIZE + 1 || field[QUARK_IPV6_SIZE] > 128)
                return 0;
            if (valid_ipv6(field)) {
                value.ipv6_prefix_length = field[QUARK_IPV6_SIZE];
                for (unsigned j = 0; j < QUARK_IPV6_SIZE; ++j)
                    value.local_ipv6[j] = field[j];
            }
            break;
        default:
            if (!read_servers(&value, tag, field, size)) return 0;
            break;
        }
    }
    if (!(seen & (UINT64_C(1) << 0x14))) return 0;
    if (!value.local_ipv4) value.count = 0;
    if (!valid_ipv6(value.local_ipv6)) value.count_ipv6 = 0;
    if (!value.count && !value.count_ipv6) return 0;
    *result = value;
    return 1;
}
