#include "quark_ims_pcscf.h"
#include <stdatomic.h>

extern int memcmp(const void *, const void *, size_t);

struct Session {
    int client;
    uint64_t generation;
    struct QuarkImsPcscf settings;
};

static struct Session sessions[8];
static uint64_t next_generation;
static atomic_flag session_lock = ATOMIC_FLAG_INIT;

static void lock(void) {
    while (atomic_flag_test_and_set_explicit(&session_lock, memory_order_acquire)) {
        /* Only bounded in-memory operations take this lock. */
    }
}

static void unlock(void) {
    atomic_flag_clear_explicit(&session_lock, memory_order_release);
}

static struct Session *find_session(int client, uint64_t generation) {
    for (size_t i = 0; i < sizeof(sessions) / sizeof(sessions[0]); ++i) {
        if (sessions[i].generation && sessions[i].client == client &&
            (!generation || generation == sessions[i].generation))
            return &sessions[i];
    }
    return NULL;
}

uint64_t quark_ims_session_begin(int client) {
    if (client < 0) return 0;
    lock();
    struct Session *slot = find_session(client, 0);
    if (!slot) {
        for (size_t i = 0; i < sizeof(sessions) / sizeof(sessions[0]); ++i) {
            if (!sessions[i].generation) {
                slot = &sessions[i];
                break;
            }
        }
    }

    uint64_t generation = 0;
    if (slot && next_generation != UINT64_MAX) {
        generation = ++next_generation;
        *slot = (struct Session){ .client = client, .generation = generation };
    }
    unlock();
    return generation;
}

void quark_ims_session_end(int client, uint64_t generation) {
    if (!generation) return;
    lock();
    struct Session *slot = find_session(client, generation);
    if (slot) *slot = (struct Session){0};
    unlock();
}

int quark_ims_session_update(int client, uint64_t generation,
                             const struct QuarkImsPcscf *settings) {
    if (!generation || !settings ||
        settings->count > QUARK_PCSCF_MAX || settings->count_ipv6 > QUARK_PCSCF_MAX)
        return 0;
    if (settings->count && !settings->local_ipv4) return 0;
    for (unsigned i = 0; i < settings->count; ++i)
        if (!settings->servers[i]) return 0;

    lock();
    struct Session *slot = find_session(client, generation);
    if (slot) slot->settings = *settings;
    unlock();
    return slot != NULL;
}

static int lookup(uint32_t local_ipv4, const uint8_t *local_ipv6, int link,
                  struct QuarkImsPcscf *settings) {
    if ((!local_ipv4 && !local_ipv6) || !settings) return 0;
    const struct Session *match = NULL;
    lock();
    for (size_t i = 0; i < sizeof(sessions) / sizeof(sessions[0]); ++i) {
        const struct QuarkImsPcscf *candidate = &sessions[i].settings;
        if (!sessions[i].generation) continue;
        if (local_ipv6) {
            if (!candidate->count_ipv6) continue;
            if (memcmp(candidate->local_ipv6, local_ipv6, QUARK_IPV6_SIZE)) {
                /* SLAAC can give Android a different IID. Quark HSIC ports 29
                 * and 30 carry rmnet_data0 and rmnet_data1 respectively. */
                unsigned port = (unsigned)sessions[i].client >> 24 & 0x7f;
                if (link < 0 || link > 1 || port != 29u + (unsigned)link ||
                    candidate->ipv6_prefix_length != 64 ||
                    (local_ipv6[0] & 0xe0) != 0x20 ||
                    memcmp(candidate->local_ipv6, local_ipv6, 8))
                    continue;
            }
        } else if (!candidate->count || candidate->local_ipv4 != local_ipv4) {
            continue;
        }
        if (match) {
            unlock();
            return 0;
        }
        match = &sessions[i];
    }
    if (match) *settings = match->settings;
    unlock();
    return match != NULL;
}

uint64_t quark_ims_session_generation(int client) {
    lock();
    struct Session *slot = find_session(client, 0);
    uint64_t generation = slot ? slot->generation : 0;
    unlock();
    return generation;
}

int quark_ims_session_lookup(uint32_t local_ipv4, struct QuarkImsPcscf *settings) {
    return lookup(local_ipv4, NULL, -1, settings);
}

int quark_ims_session_lookup_ipv6(const uint8_t local[QUARK_IPV6_SIZE], int link,
                                  struct QuarkImsPcscf *settings) {
    return lookup(0, local, link, settings);
}
