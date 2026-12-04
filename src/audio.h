#pragma once
#include <mpv/client.h>
struct ts_sideband;
struct audio_selection { int index, mode; };
void audio_next(struct audio_selection *, mpv_handle *, struct ts_sideband *, int);
void audio_report_initial(struct audio_selection *, struct ts_sideband *, int);
