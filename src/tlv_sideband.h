#pragma once
#include <stddef.h>
#include <stdint.h>
struct data_broadcast;
struct tlv_sideband;
struct tlv_sideband *tlv_sideband_create(int event_fd, struct data_broadcast *db);
void tlv_sideband_feed(struct tlv_sideband *, const uint8_t *, size_t);
void tlv_sideband_destroy(struct tlv_sideband *);
