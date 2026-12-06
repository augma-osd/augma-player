#pragma once
#include <augma/protocol/feed.h>
#include <stddef.h>
#include <stdint.h>

struct tlv_sideband;
struct tlv_sideband *tlv_sideband_create(int event_fd, AugmaFeed *feed);
void tlv_sideband_feed(struct tlv_sideband *, const uint8_t *, size_t);
void tlv_sideband_scrambling(struct tlv_sideband *, uint64_t *scrambled_pkts, uint64_t *clear_pkts);
void tlv_sideband_destroy(struct tlv_sideband *);
