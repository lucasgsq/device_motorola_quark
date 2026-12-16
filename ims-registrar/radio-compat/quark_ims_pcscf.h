#ifndef QUARK_IMS_PCSCF_H
#define QUARK_IMS_PCSCF_H

#include <stddef.h>
#include <stdint.h>

#define QUARK_PCSCF_MAX 6
#define QUARK_IPV6_SIZE 16

struct QuarkImsPcscf {
    uint32_t local_ipv4;
    uint32_t servers[QUARK_PCSCF_MAX];
    unsigned count;
    uint8_t local_ipv6[QUARK_IPV6_SIZE];
    uint8_t servers_ipv6[QUARK_PCSCF_MAX][QUARK_IPV6_SIZE];
    unsigned count_ipv6;
    uint8_t ipv6_prefix_length;
};

int quark_ims_pcscf_parse(const uint8_t *data, size_t length,
                          struct QuarkImsPcscf *result);

uint64_t quark_ims_session_begin(int client);
uint64_t quark_ims_session_generation(int client);
void quark_ims_session_end(int client, uint64_t generation);
int quark_ims_session_update(int client, uint64_t generation,
                             const struct QuarkImsPcscf *settings);
int quark_ims_session_lookup(uint32_t local_ipv4, struct QuarkImsPcscf *settings);
int quark_ims_session_lookup_ipv6(const uint8_t local[QUARK_IPV6_SIZE], int link,
                                  struct QuarkImsPcscf *settings);

#endif
