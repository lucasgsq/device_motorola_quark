#include "quark_ims_pcscf.h"

enum { kWds = 1, kUsb0 = 29, kUsb1 = 30 };

static const unsigned char *tlv(const unsigned char *data, size_t length,
                                unsigned tag, size_t wanted) {
    const unsigned char *match = NULL;
    if (!data) return NULL;
    for (size_t i = 0; i < length;) {
        if (length - i < 3) return NULL;
        size_t size = data[i + 1] | (size_t)data[i + 2] << 8;
        if (size > length - i - 3) return NULL;
        if (data[i] == tag) {
            if (match || size != wanted) return NULL;
            match = data + i + 3;
        }
        i += 3 + size;
    }
    return match;
}

int quark_wds_transport(int client, int service) {
    unsigned port = (unsigned)client >> 24 & 0x7f;
    return service == kWds && (port == kUsb0 || port == kUsb1);
}

void quark_wds_session_stop(int client, uint64_t generation) {
    quark_ims_session_end(client, generation);
}

uint64_t quark_wds_session_start(int client, const unsigned char *req, size_t length) {
    quark_ims_session_end(client, quark_ims_session_generation(client));
    const unsigned char *profile = tlv(req, length, 0x31, 1);
    const unsigned char *family = tlv(req, length, 0x19, 1);
    if (!profile || !*profile || !family || (*family != 4 && *family != 6)) return 0;
    /* Profiles can outlive the radio process. The response must identify its
     * APN as IMS before any addresses are retained or forwarded. */
    return quark_ims_session_begin(client);
}

uint64_t quark_wds_settings_request(int client, const unsigned char *req,
                                    size_t length, unsigned char output[7]) {
    const unsigned char *mask = tlv(req, length, 0x10, 4);
    uint64_t generation = quark_ims_session_generation(client);
    if (!generation || length != 7 || !mask ||
        mask[0] != 0x10 || mask[1] != 0x82 || mask[2] || mask[3]) return 0;
    const unsigned char extended[] = {0x10,4,0,0x18,0x9f,0,0};
    for (unsigned i = 0; i < sizeof(extended); ++i) output[i] = extended[i];
    return generation;
}

void quark_wds_settings_response(int client, uint64_t generation,
                                 const unsigned char *reply, size_t length) {
    struct QuarkImsPcscf settings;
    if (!generation) return;
    if (quark_ims_pcscf_parse(reply, length, &settings)) {
        quark_ims_session_update(client, generation, &settings);
    } else {
        /* Keep the generation for intervening settings updates, clear stale addresses. */
        const struct QuarkImsPcscf empty = {0};
        quark_ims_session_update(client, generation, &empty);
    }
}
