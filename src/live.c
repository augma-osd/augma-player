#include "live.h"
#include <stdio.h>
#include <string.h>

static mpv_node *member(mpv_node *node, const char *key)
{
    if (node->format != MPV_FORMAT_NODE_MAP) return 0;
    for (int i = 0; i < node->u.list->num; i++)
        if (!strcmp(node->u.list->keys[i], key)) return &node->u.list->values[i];
    return 0;
}

int live_catch_up(mpv_handle *mpv)
{
    mpv_node state;
    double position;
    int result = 0;
    if (mpv_get_property(mpv, "time-pos", MPV_FORMAT_DOUBLE, &position) < 0 ||
        mpv_get_property(mpv, "demuxer-cache-state", MPV_FORMAT_NODE, &state) < 0)
        return 0;
    mpv_node *ranges = member(&state, "seekable-ranges");
    if (ranges && ranges->format == MPV_FORMAT_NODE_ARRAY) {
        for (int i = 0; i < ranges->u.list->num; i++) {
            mpv_node *range = &ranges->u.list->values[i];
            mpv_node *start = member(range, "start"), *end = member(range, "end");
            if (start && end && start->format == MPV_FORMAT_DOUBLE &&
                end->format == MPV_FORMAT_DOUBLE && position >= start->u.double_ &&
                position <= end->u.double_ && end->u.double_ - position >= 2.0) {
                char target[48];
                snprintf(target, sizeof(target), "%.6f", end->u.double_ - 0.25);
                const char *command[] = { "seek", target, "absolute+exact", NULL };
                result = mpv_command_async(mpv, LIVE_CATCH_UP_REPLY, command) >= 0;
                break;
            }
        }
    }
    mpv_free_node_contents(&state);
    return result;
}
