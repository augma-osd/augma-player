#include "playback.h"
#include "input.h"
#include "render.h"
#include "sideband.h"
#include "common/sideband.h"
#include "common/databroadcast.h"
#include "common/video_rect.h"
#include "audio.h"
#include "live.h"
#include <mpv/client.h>
#include <mpv/stream_cb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct session { struct http_input *input; struct ts_sideband *sideband; };
static void broadcast(void *opaque, const uint8_t *data, size_t size)
{
    data_broadcast_event(opaque, SIDEBAND_TS, data, size);
}
static int64_t stream_read(void *cookie, char *buf, uint64_t size)
{
    struct session *s = cookie;
    ssize_t n = input_read(s->input, buf, size);
    if (n > 0) ts_sideband_feed(s->sideband, (const unsigned char *)buf, n);
    return n;
}
static void stream_close(void *cookie) { (void)cookie; }
static int stream_open(void *user, char *uri, mpv_stream_cb_info *info)
{
    (void)uri;
    info->cookie = user; info->read_fn = stream_read; info->close_fn = stream_close;
    return 0;
}
static int64_t now_us(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static void report(int fd, const char *name, unsigned long seq)
{
    char buf[128]; int n = snprintf(buf, sizeof(buf), "%s %lu", name, seq);
    send(fd, buf, n, MSG_NOSIGNAL);
}
static int select_program(mpv_handle *mpv, struct ts_sideband *sideband, int service)
{
    mpv_node tracks;
    if (!service) return 0;
    if (mpv_get_property(mpv, "track-list", MPV_FORMAT_NODE, &tracks) < 0) return -1;
    int video = 0, audio = 0, video_pid = ts_sideband_video_pid(sideband), audio_pid = 0;
    ts_sideband_audio(sideband, 0, &audio_pid, NULL);
    if (tracks.format == MPV_FORMAT_NODE_ARRAY) for (int i = 0; i < tracks.u.list->num; i++) {
        mpv_node *track = &tracks.u.list->values[i];
        if (track->format != MPV_FORMAT_NODE_MAP) continue;
        int64_t id = 0, source = -1; const char *type = NULL;
        for (int j = 0; j < track->u.list->num; j++) {
            const char *key = track->u.list->keys[j]; mpv_node *v = &track->u.list->values[j];
            if (!strcmp(key, "id") && v->format == MPV_FORMAT_INT64) id = v->u.int64;
            if (!strcmp(key, "src-id") && v->format == MPV_FORMAT_INT64) source = v->u.int64;
            if (!strcmp(key, "type") && v->format == MPV_FORMAT_STRING) type = v->u.string;
        }
        if (type && id && !strcmp(type, "video") && source == video_pid && video_pid) video = id;
        if (type && id && !strcmp(type, "audio") && source == audio_pid && audio_pid) audio = id;
    }
    mpv_free_node_contents(&tracks);
    if (!video && !audio) return -1;
    int64_t v = video, a = audio;
    if (video) mpv_set_property(mpv, "vid", MPV_FORMAT_INT64, &v);
    else mpv_set_property_string(mpv, "vid", "no");
    if (audio) mpv_set_property(mpv, "aid", MPV_FORMAT_INT64, &a);
    else mpv_set_property_string(mpv, "aid", "no");
    return 0;
}
int run_session(const char *command, int input_fd, int event_fd, int control_fd, int reply_fd)
{
    unsigned long seq; int service = 0; char format[16];
    int url = !strncmp(command, "PLAYURL ", 8);
    if (sscanf(command, url ? "PLAYURL %lu %15s %d" : "PLAY %lu %15s", &seq, format, &service) < 2 || strcmp(format, "ts")) return 1;
    struct session s = {0};
    const char *request = url ? strchr(command, '\n') : NULL;
    if (url && !request) return 1;
    s.input = input_open(url ? request + 1 : NULL, seq, input_fd, reply_fd);
    if (!s.input) return 1;
    struct data_broadcast *db = data_broadcast_new(seq, "/run/augma-databroadcast.sock", reply_fd);
    s.sideband = ts_sideband_create(event_fd, service, broadcast, db);
    mpv_handle *mpv = mpv_create();
    if (!mpv || !s.sideband) return 1;
    mpv_set_option_string(mpv, "terminal", "no");
    mpv_set_option_string(mpv, "hwdec", "auto-safe");
    mpv_set_option_string(mpv, "sub-auto", "no");
    mpv_set_option_string(mpv, "sid", "no");
    mpv_set_option_string(mpv, "vo", "libmpv");
    mpv_set_option_string(mpv, "keep-open", "yes");
    mpv_set_option_string(mpv, "demuxer", "lavf");
    mpv_set_option_string(mpv, "rebase-start-time", "no");
    if (service) mpv_set_option_string(mpv, "pause", "yes");
    if (mpv_initialize(mpv) < 0) return 1;
    mpv_stream_cb_add_ro(mpv, "augma", &s, stream_open);
    struct renderer *r = render_create(mpv);
    if (!r) return 1;
    const char *load[] = { "loadfile", "augma://stream", NULL };
    mpv_command_async(mpv, 0, load);
    int first = 0, stalled = 0, result = 0; int64_t last = now_us(), clock_next = 0;
    struct video_rect rect = {0};
    struct audio_selection audio_selection = {0};
    for (;;) {
        char cmd[8192]; ssize_t n = recv(control_fd, cmd, sizeof(cmd)-1, MSG_DONTWAIT);
        if (n > 0) {
            cmd[n] = 0;
            if (!strncmp(cmd, "STOP", 4)) break;
            int x,y,w,h,cw,ch;
            if (sscanf(cmd, "VIDEO_RECT %d %d %d %d %d %d", &x,&y,&w,&h,&cw,&ch) == 6) render_rect(r,x,y,w,h,cw,ch);
            if (!strcmp(cmd, "VIDEO_RECT RESET")) render_rect(r,0,0,0,0,0,0);
            if (!strcmp(cmd, "AUDIO_NEXT")) audio_next(&audio_selection, mpv, s.sideband, reply_fd);
            if (!strncmp(cmd, "DATABROADCAST ", 14)) data_broadcast_command(db, cmd + 14);
        }
        struct video_rect prev = rect;
        data_broadcast_pump(db, &rect);
        if (memcmp(&prev, &rect, sizeof(rect))) render_rect(r, rect.x, rect.y, rect.w, rect.h, rect.cw, rect.ch);
        int frame = render_dispatch(r, 20);
        if (frame < 0) { result = 1; break; }
        int64_t now = now_us();
        if (now >= clock_next) {
            double pts; int audio = mpv_get_property(mpv, "audio-pts", MPV_FORMAT_DOUBLE, &pts) >= 0;
            if (audio || mpv_get_property(mpv, "time-pos", MPV_FORMAT_DOUBLE, &pts) >= 0) {
                char msg[128];
                int len = url ? snprintf(msg, sizeof(msg), "CLOCK %lu %lld %lld %d\n", seq, (long long)(pts * 1000000), (long long)now, audio) : snprintf(msg, sizeof(msg), "CLOCK %lld %lld %d\n", (long long)(pts * 1000000), (long long)now, audio);
                send(reply_fd, msg, len, MSG_DONTWAIT | MSG_NOSIGNAL);
            }
            clock_next = now + 250000;
            live_catch_up(mpv);
        }
        if (frame) {
            last = now_us();
            if (!first) { first = 1; report(reply_fd, "FIRST_FRAME", seq); }
            if (stalled) { stalled = 0; report(reply_fd, "VIDEO_RESUMED", seq); }
        } else if (first && !stalled && now_us() - last > 2000000) {
            stalled = 1; report(reply_fd, "VIDEO_STALLED", seq);
        }
        mpv_event *ev;
        while ((ev = mpv_wait_event(mpv, 0))->event_id != MPV_EVENT_NONE) {
            if (ev->event_id == MPV_EVENT_FILE_LOADED) {
                if (select_program(mpv, s.sideband, service) < 0) { result = 1; goto done; }
                audio_report_initial(&audio_selection, s.sideband, reply_fd);
                if (service) { int pause = 0; mpv_set_property(mpv, "pause", MPV_FORMAT_FLAG, &pause); }
            }
            if (ev->event_id == MPV_EVENT_END_FILE) {
                mpv_event_end_file *end = ev->data;
                if (end->reason == MPV_END_FILE_REASON_ERROR) result = 1;
                if (first && !stalled) report(reply_fd, "VIDEO_STALLED", seq);
                goto done;
            }
        }
    }
done:
    render_destroy(r); mpv_terminate_destroy(mpv); ts_sideband_destroy(s.sideband); data_broadcast_free(db); input_close(s.input);
    return result;
}
