#include "audio.h"
#include "sideband.h"
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

static void report(int fd, const char *kind, int value, int total)
{
    char msg[64];
    int n = total < 0 ? snprintf(msg, sizeof(msg), "%s %d\n", kind, value)
                      : snprintf(msg, sizeof(msg), "%s %d %d\n", kind, value, total);
    send(fd, msg, n, MSG_DONTWAIT | MSG_NOSIGNAL);
}

static int track_id(mpv_handle *mpv, int pid)
{
    mpv_node list;
    if (mpv_get_property(mpv, "track-list", MPV_FORMAT_NODE, &list) < 0) return -1;
    int result = -1;
    if (list.format == MPV_FORMAT_NODE_ARRAY) {
        for (int i = 0; i < list.u.list->num; i++) {
            mpv_node *entry = &list.u.list->values[i];
            if (entry->format != MPV_FORMAT_NODE_MAP) continue;
            int id = -1, source = -1, audio = 0;
            for (int j = 0; j < entry->u.list->num; j++) {
                const char *key = entry->u.list->keys[j];
                mpv_node *v = &entry->u.list->values[j];
                if (!strcmp(key, "id") && v->format == MPV_FORMAT_INT64) id = v->u.int64;
                if (!strcmp(key, "src-id") && v->format == MPV_FORMAT_INT64) source = v->u.int64;
                if (!strcmp(key, "type") && v->format == MPV_FORMAT_STRING) audio = !strcmp(v->u.string, "audio");
            }
            if (audio && source == pid) { result = id; break; }
        }
    }
    mpv_free_node_contents(&list);
    return result;
}

void audio_report_initial(struct audio_selection *s, struct ts_sideband *ts, int fd)
{
    int total = ts_sideband_audio(ts, -1, NULL, NULL);
    if (total) report(fd, "AUDIO", s->index + 1, total);
}

void audio_next(struct audio_selection *s, mpv_handle *mpv, struct ts_sideband *ts, int fd)
{
    int pid, dual;
    int total = ts_sideband_audio(ts, s->index, &pid, &dual);
    if (!total) { report(fd, "AUDIO", 0, 0); return; }
    if (dual && s->mode < 2) s->mode++;
    else if (total > 1) {
        s->index = (s->index + 1) % total;
        ts_sideband_audio(ts, s->index, &pid, &dual);
        s->mode = dual ? 1 : 0;
        int64_t id = track_id(mpv, pid);
        if (id < 0 || mpv_set_property(mpv, "aid", MPV_FORMAT_INT64, &id) < 0) return;
        report(fd, "AUDIO", s->index + 1, total);
    } else if (dual) s->mode = 0;
    else { report(fd, "AUDIO", 1, 1); return; }
    const char *filter = s->mode == 1 ? "lavfi=[pan=stereo|c0=c0|c1=c0]" :
                         s->mode == 2 ? "lavfi=[pan=stereo|c0=c1|c1=c1]" : "";
    if (mpv_set_property_string(mpv, "af", filter) >= 0 && dual) report(fd, "MONO", s->mode, -1);
}
