/* Return an unconsumed ISP snapshot buffer on the XT1225 HAL3 route. */
#include <dlfcn.h>
#include <stdint.h>
#include <string.h>

typedef int (*Forward)(void *, void *, unsigned int);
typedef int (*SessionLookup)(void *, unsigned int, void **);
typedef void *(*Find)(void *, void *, int (*)(void *, void *));

static void *lookup(const char *library, const char *symbol) {
    void *handle = dlopen(library, RTLD_NOW | RTLD_NOLOAD);
    if (!handle)
        return NULL;
    void *function = dlsym(handle, symbol);
    dlclose(handle);
    return function;
}

static uint32_t word(const void *pointer, unsigned int offset) {
    uint32_t value;
    memcpy(&value, (const unsigned char *)pointer + offset, sizeof(value));
    return value;
}

static void *field_pointer(const void *structure, unsigned int offset) {
    return (void *)(uintptr_t)word(structure, offset);
}

static void write_word(void *pointer, unsigned int offset, uint32_t value) {
    memcpy((unsigned char *)pointer + offset, &value, sizeof(value));
}

static int match_identity(void *node, void *identity) {
    return node && word(node, 0) == *(const uint32_t *)identity;
}

__attribute__((visibility("default")))
int isp_util_forward_event_downstream_to_type(void *module, void *event, unsigned int type) {
    const char *isp = "libmmcamera2_isp_modules.so";
    Forward forward = (Forward)lookup(isp, "isp_util_forward_event_downstream_to_type");
    if (!forward)
        return 0;

    /* MCT ISP divert event for the still stream in the rear capture session. */
    if (!module || !event || type != 2 || word(event, 0) != 2 ||
        word(event, 4) != 0x20003 || word(event, 12) != 0x22)
        return forward(module, event, type);

    void *payload = field_pointer(event, 20);
    if (!payload || word(payload, 0x54))
        return forward(module, event, type);

    SessionLookup session_lookup = (SessionLookup)lookup(isp, "isp_util_get_session_params");
    Find find = (Find)lookup("liboemcamera.so", "mct_list_find_custom");
    uint32_t identity = word(event, 4);
    void *session = NULL;
    if (!session_lookup || !find || !session_lookup(module, identity >> 16, &session) ||
        !session)
        return forward(module, event, type);

    unsigned int streaming = 0, peers = 0, matching = 0;
    for (unsigned int i = 0; i < 4; ++i) {
        void *port = field_pointer(session, 0x59658 + i * 4);
        if (!port || word(port, 0x34) != 1)
            continue;
        streaming |= 1U << i;
        if (field_pointer(port, 0x38))
            peers |= 1U << i;
        void *identities = field_pointer(port, 8);
        if (identities && find(identities, &identity, match_identity))
            matching |= 1U << i;
    }

    int rc = forward(module, event, type);
    /* Only the stats port matched. No downstream consumer owns this buffer. */
    if (rc == 1 && streaming == 3 && matching == 1 && peers == 3 &&
        !word(payload, 0x54)) {
        write_word(payload, 0x54, 1);
        write_word(payload, 0x58, 1);
    }
    return rc;
}
