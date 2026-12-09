#pragma once
#include <mpv/client.h>
#include <stdint.h>

struct ts_sideband;
struct audio_selection { int index, mode; };
void audio_next(struct audio_selection *, mpv_handle *, struct ts_sideband *, int reply_fd, uint32_t seq);
void audio_report_initial(struct audio_selection *, struct ts_sideband *, int reply_fd, uint32_t seq);
void audio_next_tlv(struct audio_selection *, mpv_handle *, int dual, int reply_fd, uint32_t seq);
