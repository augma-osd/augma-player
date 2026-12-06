#pragma once
#include <mpv/client.h>
#include <string.h>

static inline int augma_video_defaults(mpv_handle *mpv, const char *format)
{
    if (!strcmp(format, "ts"))
        return mpv_set_option_string(mpv, "vf", "lavfi=[yadif=mode=1:parity=-1:deint=1]");
    return 0;
}
