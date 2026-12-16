#include "quark_ims_pcscf.h"

extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int dlclose(void *);

#ifndef QUARK_RIL_TARGET
#define QUARK_RIL_TARGET "libril.so"
#endif
#ifndef QUARK_HIDL_TARGET
#define QUARK_HIDL_TARGET "libhidlbase.so"
#endif

#define CONVERT_SYMBOL "_Z23convertRilDataCallToHalP26RIL_Data_Call_Response_v11RN7android8hardware5radio4V1_019SetupDataCallResultE"
#define ASSIGN_SYMBOL "_ZN7android8hardware11hidl_stringaSEPKc"

struct RilDataCallV11 {
    int status, retry, cid, active;
    const char *type, *ifname, *addresses, *dnses, *gateways, *pcscf;
    int mtu;
};

_Static_assert(sizeof(struct RilDataCallV11) == 44, "expected ARM32 RIL v11");
_Static_assert(offsetof(struct RilDataCallV11, pcscf) == 36, "expected pcscf field");

/* Android ARM32 networking constants and libc prototypes. */
enum { kIpv4 = 2, kIpv6 = 10, kNumericAddressSize = 46 };
#define QUARK_PCSCF_TEXT_SIZE (2 * QUARK_PCSCF_MAX * kNumericAddressSize)
extern int inet_pton(int, const char *, void *);
extern const char *inet_ntop(int, const void *, char *, unsigned int);

static char *append_address(char *output, char *end, int family, const void *address,
                            int add_space) {
    char text[kNumericAddressSize];
    if (!inet_ntop(family, address, text, sizeof(text)) ||
        end - output < kNumericAddressSize + add_space)
        return output;
    if (add_space) *output++ = ' ';
    for (const char *c = text; *c; ++c) *output++ = *c;
    *output = '\0';
    return output;
}

static int pcscf_for_call(const struct RilDataCallV11 *call,
                           char output[QUARK_PCSCF_TEXT_SIZE]) {
    if (!call || call->status || (call->active != 1 && call->active != 2) ||
        !call->ifname || !call->addresses || (call->pcscf && *call->pcscf))
        return 0;
    const char prefix[] = "rmnet_data";
    for (size_t i = 0; i < sizeof(prefix) - 1; ++i)
        if (call->ifname[i] != prefix[i]) return 0;

    int link = -1;
    const char *index = call->ifname + sizeof(prefix) - 1;
    if ((index[0] == '0' || index[0] == '1') && index[1] == '\0')
        link = index[0] - '0';
    int added_ipv4 = 0, added_ipv6 = 0;
    char *out = output;
    *out = '\0';
    for (const char *p = call->addresses; *p && (!added_ipv4 || !added_ipv6);) {
        if (*p == ' ') {
            ++p;
            continue;
        }
        const char *start = p;
        while (*p && *p != ' ' && *p != '/') ++p;
        size_t length = (size_t)(p - start);
        while (*p && *p != ' ') ++p;
        if (!length || length >= kNumericAddressSize) continue;
        char local[kNumericAddressSize];
        for (size_t i = 0; i < length; ++i) local[i] = start[i];
        local[length] = '\0';

        uint8_t bytes[QUARK_IPV6_SIZE];
        struct QuarkImsPcscf settings;
        if (!added_ipv4 && inet_pton(kIpv4, local, bytes) == 1) {
            uint32_t ipv4 = (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
                            (uint32_t)bytes[2] << 8 | bytes[3];
            if (!quark_ims_session_lookup(ipv4, &settings)) continue;
            for (unsigned i = 0; i < settings.count; ++i) {
                uint32_t address = settings.servers[i];
                uint8_t server[4] = {address >> 24, address >> 16, address >> 8, address};
                out = append_address(out, output + QUARK_PCSCF_TEXT_SIZE, kIpv4, server, out != output);
            }
            added_ipv4 = 1;
        } else if (!added_ipv6 && inet_pton(kIpv6, local, bytes) == 1 &&
                   quark_ims_session_lookup_ipv6(bytes, link, &settings)) {
            for (unsigned i = 0; i < settings.count_ipv6; ++i)
                out = append_address(out, output + QUARK_PCSCF_TEXT_SIZE, kIpv6,
                                    settings.servers_ipv6[i], out != output);
            added_ipv6 = 1;
        }
    }
    return out != output;
}

void quark_convert_ril_v11(struct RilDataCallV11 *, void *) __asm__(CONVERT_SYMBOL);

void quark_convert_ril_v11(struct RilDataCallV11 *call, void *result) {
    void *ril = dlopen(QUARK_RIL_TARGET, 2);
    if (!ril) return;
    void (*convert)(struct RilDataCallV11 *, void *) = dlsym(ril, CONVERT_SYMBOL);
    if (!convert || convert == quark_convert_ril_v11) {
        dlclose(ril);
        return;
    }
    convert(call, result);

    char pcscf[QUARK_PCSCF_TEXT_SIZE];
    if (result && pcscf_for_call(call, pcscf)) {
        void *hidl = dlopen(QUARK_HIDL_TARGET, 2);
        if (hidl) {
            void *(*assign)(void *, const char *) = dlsym(hidl, ASSIGN_SYMBOL);
            if (assign) assign((unsigned char *)result + 0x60, pcscf);
            dlclose(hidl);
        }
    }
    dlclose(ril);
}
