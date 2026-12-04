#pragma once
#include <mpv/client.h>

/* Called on the playback thread for a resident live stream. */
void live_catch_up(mpv_handle *mpv);
