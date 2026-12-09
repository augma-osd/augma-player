#include "audio.h"
#include "playback.h"
#include "sideband.h"
#include <augma/protocol/player_ctl.h>
#include <string.h>

static void report_audio(int fd, uint32_t seq, uint16_t index, uint16_t count)
{
    AugmaPctlAudioStatus st = { .index = index, .count = count };
    (void)augma_reply_send(fd, AUGMA_PCTL_AUDIO_STATUS, seq, &st, sizeof(st));
}

static void report_mono(int fd, uint32_t seq, uint32_t mode)
{
    (void)augma_reply_send(fd, AUGMA_PCTL_AUDIO_MONO, seq, &mode, sizeof(mode));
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
                if (!strcmp(key, "id") && v->format == MPV_FORMAT_INT64) id = (int)v->u.int64;
                if (!strcmp(key, "src-id") && v->format == MPV_FORMAT_INT64) source = (int)v->u.int64;
                if (!strcmp(key, "type") && v->format == MPV_FORMAT_STRING) audio = !strcmp(v->u.string, "audio");
            }
            if (audio && source == pid) { result = id; break; }
        }
    }
    mpv_free_node_contents(&list);
    return result;
}

void audio_report_initial(struct audio_selection *s, struct ts_sideband *ts, int fd, uint32_t seq)
{
    int total = ts_sideband_audio(ts, -1, NULL, NULL);
    if (total > 0) report_audio(fd, seq, (uint16_t)(s->index + 1), (uint16_t)total);
}

void audio_next(struct audio_selection *s, mpv_handle *mpv, struct ts_sideband *ts, int fd, uint32_t seq)
{
    int pid, dual;
    int total = ts_sideband_audio(ts, s->index, &pid, &dual);
    if (total <= 0) { report_audio(fd, seq, 0, 0); return; }
    int mode = s->mode;
    if (dual && mode < 2) mode++;
    else if (total > 1) {
        int index = (s->index + 1) % total;
        ts_sideband_audio(ts, index, &pid, &dual);
        mode = dual ? 1 : 0;
        int64_t id = track_id(mpv, pid);
        if (id < 0 || mpv_set_property(mpv, "aid", MPV_FORMAT_INT64, &id) < 0) return;
        s->index = index;
        report_audio(fd, seq, (uint16_t)(index + 1), (uint16_t)total);
    } else if (dual) mode = 0;
    else { report_audio(fd, seq, 1, 1); return; }
    const char *filter = mode == 1 ? "lavfi=[pan=stereo|c0=c0|c1=c0]" :
                         mode == 2 ? "lavfi=[pan=stereo|c0=c1|c1=c1]" : "";
    if (mpv_set_property_string(mpv, "af", filter) >= 0) {
        s->mode = mode;
        if (dual) report_mono(fd, seq, (uint32_t)mode);
    }
}

void audio_next_tlv(struct audio_selection *s, mpv_handle *mpv, int dual, int fd, uint32_t seq)
{
    if (dual < 0) { report_audio(fd, seq, 0, 0); return; }
    if (!dual) { report_audio(fd, seq, 1, 1); return; }
    int mode = (s->mode + 1) % 3;
    const char *filter = mode == 1 ? "lavfi=[pan=stereo|c0=c0|c1=c0]" :
                         mode == 2 ? "lavfi=[pan=stereo|c0=c1|c1=c1]" : "";
    if (mpv_set_property_string(mpv, "af", filter) >= 0) {
        s->mode = mode;
        report_mono(fd, seq, (uint32_t)mode);
    }
}
