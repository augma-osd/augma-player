#include "playback.h"
#include "input.h"
#include "render.h"
#include "sideband.h"
#include "common/sideband.h"
#include "common/databroadcast.h"
#include "common/video_rect.h"
#include "audio.h"
#include "live.h"
#include "tlv_sideband.h"
#include "video_defaults.h"
#include "recorded_tlv.h"
#include <mpv/client.h>
#include <mpv/stream_cb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

struct session { struct http_input *input; struct ts_sideband *sideband; struct tlv_sideband *tlv_sideband; struct recorded_tlv *recorded; mpv_handle *mpv; double pending_seek; int seek_pending; int tlv, converted_fd, converter_input, file_fd; int64_t file_size; unsigned char *prefix; size_t prefix_size, prefix_pos; pid_t converter; pthread_t feeder; };
static int input_format(const unsigned char *b, size_t n)
{
    for (size_t i = 0; i + 376 < n; i++)
        if (b[i] == 0x47 && b[i+188] == 0x47 && b[i+376] == 0x47) return 1;
    for (size_t i = 0; i + 4 <= n; i++) {
        unsigned t = b[i+1];
        if (b[i] != 0x7f || !(t == 1 || t == 2 || t == 3 || t == 0xfe || t == 0xff)) continue;
        size_t next = i + 4 + ((size_t)b[i+2] << 8) + b[i+3];
        if (next + 4 <= n && b[next] == 0x7f && (b[next+1] == 1 || b[next+1] == 2 || b[next+1] == 3 || b[next+1] == 0xfe || b[next+1] == 0xff)) return 2;
    }
    return 0;
}
static ssize_t session_input_read(struct session *s, void *buf, size_t size)
{
    if (s->prefix_pos < s->prefix_size) {
        size_t n = s->prefix_size - s->prefix_pos;
        if (n > size) n = size;
        memcpy(buf, s->prefix + s->prefix_pos, n); s->prefix_pos += n; return n;
    }
    return input_read(s->input, buf, size);
}
static double timeline_duration(void *opaque) { return recorded_tlv_duration(((struct session *)opaque)->recorded); }
static double timeline_position(void *opaque)
{
    struct session *s = opaque; double p = 0;
    mpv_get_property(s->mpv, "time-pos", MPV_FORMAT_DOUBLE, &p);
    return recorded_tlv_position_base(s->recorded) + p;
}
static void timeline_seek(void *opaque, double seconds)
{
    struct session *s = opaque;
    if (recorded_tlv_seek_ready(s->recorded) == 1) { s->pending_seek = seconds; s->seek_pending = 1; }
}
static void *feed_converter(void *opaque)
{
    struct session *s = opaque; unsigned char buf[32768]; ssize_t n;
    while ((n = session_input_read(s, buf, sizeof(buf))) > 0) {
        tlv_sideband_feed(s->tlv_sideband, buf, n);
        ssize_t off = 0;
        while (off < n) { ssize_t w = write(s->converter_input, buf + off, n - off); if (w <= 0) goto done; off += w; }
    }
done:
    close(s->converter_input); s->converter_input = -1; return NULL;
}
static void broadcast(void *opaque, const uint8_t *data, size_t size)
{
    data_broadcast_event(opaque, SIDEBAND_TS, data, size);
}
static void recorded_raw(void *opaque, const uint8_t *data, size_t size)
{
    tlv_sideband_feed(opaque, data, size);
}
static int64_t stream_read(void *cookie, char *buf, uint64_t size)
{
    struct session *s = cookie;
    ssize_t n = s->recorded ? recorded_tlv_read(s->recorded, buf, size) : s->tlv ? read(s->converted_fd, buf, size) : session_input_read(s, buf, size);
    if (n > 0 && !s->tlv) ts_sideband_feed(s->sideband, (const unsigned char *)buf, n);
    return n;
}
static void stream_close(void *cookie) { (void)cookie; }
static void stream_cancel(void *cookie)
{
    struct session *s = cookie;
    if (s->recorded) recorded_tlv_interrupt(s->recorded);
}
static int64_t stream_seek(void *cookie, int64_t offset)
{
    struct session *s = cookie;
    return lseek(s->file_fd, offset, SEEK_SET);
}
static int64_t stream_size(void *cookie)
{
    return ((struct session *)cookie)->file_size;
}
static int stream_open(void *user, char *uri, mpv_stream_cb_info *info)
{
    (void)uri;
    info->cookie = user; info->read_fn = stream_read; info->close_fn = stream_close;
    struct session *s = user;
    if (s->recorded) info->cancel_fn = stream_cancel;
    if (s->file_fd >= 0 && !s->tlv) { info->seek_fn = stream_seek; info->size_fn = stream_size; }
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
    if (sscanf(command, url ? "PLAYURL %lu %15s %d" : "PLAY %lu %15s", &seq, format, &service) < 2 || (strcmp(format, "ts") && strcmp(format, "tlv") && strcmp(format, "auto"))) return 1;
    struct session s = {0};
    struct stat input_stat;
    int live = url || fstat(input_fd, &input_stat) || !S_ISREG(input_stat.st_mode);
    s.file_fd = live ? -1 : input_fd;
    if (!live) s.file_size = input_stat.st_size;
    const char *request = url ? strchr(command, '\n') : NULL;
    if (url && !request) return 1;
    s.input = input_open(url ? request + 1 : NULL, seq, input_fd, reply_fd);
    if (!s.input) return 1;
    if (!strcmp(format, "auto")) {
        const size_t cap = 131080;
        s.prefix = malloc(cap);
        if (!s.prefix) return 1;
        int detected = 0;
        while (!detected && s.prefix_size < cap) {
            ssize_t n = live ? input_read(s.input, s.prefix + s.prefix_size, cap - s.prefix_size) : pread(input_fd, s.prefix + s.prefix_size, cap - s.prefix_size, s.prefix_size);
            if (n <= 0) break;
            s.prefix_size += n;
            detected = input_format(s.prefix, s.prefix_size);
        }
        if (!detected) { free(s.prefix); input_close(s.input); return 1; }
        strcpy(format, detected == 2 ? "tlv" : "ts");
        if (!live) { free(s.prefix); s.prefix = NULL; s.prefix_size = 0; }
    }
    s.tlv = !strcmp(format, "tlv");
    struct data_broadcast *db = data_broadcast_new(seq, "/run/augma-databroadcast.sock", reply_fd);
    s.sideband = ts_sideband_create(event_fd, service, broadcast, db);
    if (s.tlv) s.tlv_sideband = tlv_sideband_create(event_fd, db);
    if (s.tlv && !live) {
        s.recorded = recorded_tlv_open(input_fd);
        if (!s.recorded) return 1;
        recorded_tlv_set_raw_callback(s.recorded, recorded_raw, s.tlv_sideband);
    } else if (s.tlv) {
        signal(SIGPIPE, SIG_IGN);
        int in[2], out[2]; if (pipe(in) || pipe(out)) return 1;
        s.converter = fork();
        if (s.converter < 0) return 1;
        if (!s.converter) {
#ifdef __linux__
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() == 1) _exit(1);
#endif
            dup2(in[0], STDIN_FILENO); dup2(out[1], STDOUT_FILENO);
            close(in[0]); close(in[1]); close(out[0]); close(out[1]);
            long maxfd = sysconf(_SC_OPEN_MAX);
            for (int fd = 3; fd < maxfd; fd++) close(fd);
            execlp("tlvdemux", "tlvdemux", "pipe", "-", (char *)NULL);
            _exit(127);
        }
        close(in[0]); close(out[1]); s.converter_input = in[1]; s.converted_fd = out[0];
        if (pthread_create(&s.feeder, NULL, feed_converter, &s)) return 1;
    }
    mpv_handle *mpv = mpv_create();
    s.mpv = mpv;
    if (!mpv || !s.sideband) return 1;
    mpv_set_option_string(mpv, "terminal", "no");
    mpv_set_option_string(mpv, "hwdec", "auto-safe");
    mpv_set_option_string(mpv, "sub-auto", "no");
    mpv_set_option_string(mpv, "sid", "no");
    mpv_set_option_string(mpv, "vo", "libmpv");
    mpv_set_option_string(mpv, "keep-open", "yes");
    if (getenv("AUGMA_PLAYER_DESKTOP")) {
        mpv_set_option_string(mpv, "osc", "no");
        mpv_set_option_string(mpv, "input-default-bindings", "yes");
    }
    augma_video_defaults(mpv, format);
    mpv_set_option_string(mpv, "demuxer", "lavf");
    mpv_set_option_string(mpv, "rebase-start-time", s.recorded ? "yes" : "no");
    if (service && !s.tlv) mpv_set_option_string(mpv, "pause", "yes");
    if (mpv_initialize(mpv) < 0) return 1;
    mpv_stream_cb_add_ro(mpv, "augma", &s, stream_open);
    struct renderer *r = render_create(mpv);
    if (!r) return 1;
    struct recording_timeline timeline = { &s, timeline_duration, timeline_position, timeline_seek };
    if (s.recorded) render_set_timeline(r, &timeline);
    const char *load[] = { "loadfile", "augma://stream", NULL };
    mpv_command_async(mpv, 0, load);
    int first = 0, stalled = 0, result = 0; int64_t last = now_us(), clock_next = 0;
    struct video_rect rect = {0};
    struct audio_selection audio_selection = {0};
    for (;;) {
        if (s.seek_pending) {
            s.seek_pending = 0;
            const char *stop[] = { "stop", NULL };
            mpv_command(mpv, stop);
            if (recorded_tlv_seek(s.recorded, s.pending_seek) < 0) { result = 1; break; }
            mpv_command_async(mpv, 0, load);
        }
        char cmd[8192]; ssize_t n = recv(control_fd, cmd, sizeof(cmd)-1, MSG_DONTWAIT);
        if (n > 0) {
            cmd[n] = 0;
            if (!strncmp(cmd, "STOP", 4)) break;
            int x,y,w,h,cw,ch;
            if (sscanf(cmd, "VIDEO_RECT %d %d %d %d %d %d", &x,&y,&w,&h,&cw,&ch) == 6) render_rect(r,x,y,w,h,cw,ch);
            if (!strcmp(cmd, "VIDEO_RECT RESET")) render_rect(r,0,0,0,0,0,0);
            if (!strcmp(cmd, "AUDIO_NEXT")) {
                if (s.tlv) send(reply_fd, "AUDIO 1 1\n", 10, MSG_DONTWAIT | MSG_NOSIGNAL);
                else audio_next(&audio_selection, mpv, s.sideband, reply_fd);
            }
            if (!strncmp(cmd, "DATABROADCAST ", 14)) data_broadcast_command(db, cmd + 14);
        }
        struct video_rect prev = rect;
        data_broadcast_pump(db, &rect);
        if (memcmp(&prev, &rect, sizeof(rect))) render_rect(r, rect.x, rect.y, rect.w, rect.h, rect.cw, rect.ch);
        int frame = render_dispatch(r, 20);
        if (frame == -2) { report(reply_fd, "DESKTOP_CLOSED", seq); break; }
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
            if (live) live_catch_up(mpv);
        }
        if (frame) {
            last = now_us();
            if (!first) { first = 1; report(reply_fd, "FIRST_FRAME", seq); }
            if (stalled) { stalled = 0; report(reply_fd, "VIDEO_RESUMED", seq); }
        } else if (live && first && !stalled && now_us() - last > 2000000) {
            stalled = 1; report(reply_fd, "VIDEO_STALLED", seq);
        }
        mpv_event *ev;
        while ((ev = mpv_wait_event(mpv, 0))->event_id != MPV_EVENT_NONE) {
            if (ev->event_id == MPV_EVENT_FILE_LOADED) {
                if (!s.tlv && select_program(mpv, s.sideband, service) < 0) { result = 1; goto done; }
                if (!s.tlv) audio_report_initial(&audio_selection, s.sideband, reply_fd);
                else send(reply_fd, "AUDIO 1 1\n", 10, MSG_DONTWAIT | MSG_NOSIGNAL);
                if (service && !s.tlv) { int pause = 0; mpv_set_property(mpv, "pause", MPV_FORMAT_FLAG, &pause); }
            }
            if (ev->event_id == MPV_EVENT_END_FILE) {
                mpv_event_end_file *end = ev->data;
                if (end->reason == MPV_END_FILE_REASON_STOP) continue;
                if (end->reason == MPV_END_FILE_REASON_ERROR) result = 1;
                if (live && first && !stalled) report(reply_fd, "VIDEO_STALLED", seq);
                goto done;
            }
        }
    }
done:
    render_destroy(r); mpv_terminate_destroy(mpv);
    if (s.recorded) recorded_tlv_close(s.recorded);
    else if (s.tlv) { kill(s.converter, SIGTERM); pthread_cancel(s.feeder); pthread_join(s.feeder, NULL); close(s.converted_fd); if (s.converter_input >= 0) close(s.converter_input); waitpid(s.converter, NULL, 0); }
    if (s.tlv) tlv_sideband_destroy(s.tlv_sideband);
    ts_sideband_destroy(s.sideband); data_broadcast_free(db); input_close(s.input); free(s.prefix);
    return result;
}
