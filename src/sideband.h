#pragma once
#include <stdint.h>
#include <stddef.h>
struct ts_sideband;
int ts_sideband_pmt_pid(struct ts_sideband *);
void ts_sideband_catch_up(struct ts_sideband *, unsigned service_id);
struct ts_sideband *ts_sideband_create(int event_fd, unsigned service_id, void (*broadcast)(void *, const uint8_t *, size_t), void *opaque);
void ts_sideband_feed(struct ts_sideband *, const uint8_t *, size_t);
void ts_sideband_destroy(struct ts_sideband *);
int ts_sideband_audio(struct ts_sideband *, int index, int *pid, int *dual);
int ts_sideband_video_pts(struct ts_sideband *, int64_t *pts_us);
int ts_sideband_video_pid(struct ts_sideband *);
void ts_sideband_scrambling(struct ts_sideband *, uint64_t *scrambled_pkts, uint64_t *clear_pkts);
