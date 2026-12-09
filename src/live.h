#pragma once
#include <mpv/client.h>

#define LIVE_CATCH_UP_REPLY UINT64_C(0x4155474d41)

/* Called on the playback thread for a resident live stream. */
int live_catch_up(mpv_handle *mpv);
