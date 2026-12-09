#include "playback.h"
#include "input.h"
#include "render.h"
#include "sideband.h"
#include "audio.h"
#include "live.h"
#include "tlv_sideband.h"
#include "video_defaults.h"
#include "recorded_tlv.h"
#include <augma/protocol/ctl.h>
#include <augma/protocol/feed.h>
#include <augma/protocol/player_ctl.h>
#include <augma/protocol/sideband.h>
#include <mpv/client.h>
#include <mpv/stream_cb.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <signal.h>
#include <sys/wait.h>
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

static pthread_mutex_t reply_mutex = PTHREAD_MUTEX_INITIALIZER;

int augma_reply_send(int reply_fd, uint16_t type, uint32_t seq, const void *payload, uint32_t size)
{
    if (reply_fd < 0) return -1;
    pthread_mutex_lock(&reply_mutex);
    int rc = augma_ctl_send(reply_fd, type, seq, payload, size, NULL, 0);
    pthread_mutex_unlock(&reply_mutex);
    return rc;
}

struct session {
    struct http_input *input;
    struct ts_sideband *sideband;
    struct tlv_sideband *tlv_sideband;
    AugmaFeed *broadcast_feed;
    unsigned service_id;
    struct recorded_tlv *recorded;
    mpv_handle *mpv;
    double pending_seek;
    int seek_pending;
    int tlv;
    int converted_fd;
    int converter_input;
    int converter_control;
    unsigned ts_service;
    unsigned char ts_raw[32712], ts_packet[188];
    size_t ts_raw_pos, ts_raw_size, ts_packet_pos, ts_packet_fill;
    int file_fd;
    int64_t file_size;
    unsigned char *prefix;
    size_t prefix_size, prefix_pos;
    pid_t converter;
    pthread_t feeder;
    int feeder_started;
    int sideband_tx, sideband_rx;
    pthread_t sideband_thread;
    int sideband_started;
    atomic_int sideband_stopping;
};

static int input_format(const unsigned char *b, size_t n)
{
    for (size_t i = 0; i + 376 < n; i++)
        if (b[i] == 0x47 && b[i + 188] == 0x47 && b[i + 376] == 0x47) return 1;
    for (size_t i = 0; i + 4 <= n; i++) {
        unsigned t = b[i + 1];
        if (b[i] != 0x7f || !(t == 1 || t == 2 || t == 3 || t == 0xfe || t == 0xff)) continue;
        size_t next = i + 4 + ((size_t)b[i + 2] << 8) + b[i + 3];
        if (next + 4 <= n && b[next] == 0x7f &&
            (b[next + 1] == 1 || b[next + 1] == 2 || b[next + 1] == 3 || b[next + 1] == 0xfe || b[next + 1] == 0xff))
            return 2;
    }
    return 0;
}

static ssize_t session_input_read(struct session *s, void *buf, size_t size)
{
    if (s->prefix_pos < s->prefix_size) {
        size_t n = s->prefix_size - s->prefix_pos;
        if (n > size) n = size;
        memcpy(buf, s->prefix + s->prefix_pos, n);
        s->prefix_pos += n;
        return (ssize_t)n;
    }
    return input_read(s->input, buf, size);
}

static double timeline_duration(void *opaque)
{
    return recorded_tlv_duration(((struct session *)opaque)->recorded);
}

static double timeline_position(void *opaque)
{
    struct session *s = opaque;
    double p = 0;
    mpv_get_property(s->mpv, "time-pos", MPV_FORMAT_DOUBLE, &p);
    return recorded_tlv_position_base(s->recorded) + p;
}

static void timeline_seek(void *opaque, double seconds)
{
    struct session *s = opaque;
    if (recorded_tlv_seek_ready(s->recorded) == 1) {
        s->pending_seek = seconds;
        s->seek_pending = 1;
    }
}

static void *feed_converter(void *opaque)
{
    struct session *s = opaque;
    unsigned char buf[32768];
    ssize_t n;
    uint64_t sideband_generation = 0;
    int sideband_dropped = 0;
    while ((n = session_input_read(s, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(s->converter_input, buf + off, (size_t)(n - off));
            if (w <= 0) goto done;
            off += w;
        }
        struct iovec vec[2] = {{&sideband_generation, sizeof(sideband_generation)}, {buf, (size_t)n}};
        struct msghdr msg = {0};
        msg.msg_iov = vec; msg.msg_iovlen = 2;
        ssize_t sent = sendmsg(s->sideband_tx, &msg, MSG_DONTWAIT);
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS)) {
            if (!sideband_dropped) ++sideband_generation;
            sideband_dropped = 1;
        } else if (sent < 0) goto done;
        else sideband_dropped = 0;
    }
done:
    if (s->converter_input >= 0) {
        close(s->converter_input);
        s->converter_input = -1;
    }
    uint64_t end = UINT64_MAX;
    (void)send(s->sideband_tx, &end, sizeof(end), MSG_DONTWAIT);
    return NULL;
}

static void *feed_sideband(void *opaque)
{
    struct session *s = opaque;
    unsigned char buf[32768 + sizeof(uint64_t)];
    ssize_t n;
    uint64_t generation = 0;
    while (!atomic_load(&s->sideband_stopping) && (n = read(s->sideband_rx, buf, sizeof(buf))) > 0) {
        uint64_t next;
        memcpy(&next, buf, sizeof(next));
        if (next == UINT64_MAX) break;
        if (next != generation) {
            augma_feed_reset(s->broadcast_feed, false);
            tlv_sideband_catch_up(s->tlv_sideband, s->service_id);
            generation = next;
        }
        tlv_sideband_feed(s->tlv_sideband, buf + sizeof(next), (size_t)n - sizeof(next));
    }
    return NULL;
}

static void broadcast(void *opaque, const uint8_t *data, size_t size)
{
    augma_feed_push_ts_bytes((AugmaFeed *)opaque, data, size);
}

static void recorded_raw(void *opaque, const uint8_t *data, size_t size)
{
    tlv_sideband_feed((struct tlv_sideband *)opaque, data, size);
}

static void ts_select_pat(unsigned char *packet, unsigned service, unsigned pmt)
{
    if (packet[0] != 0x47 || (packet[1] & 0x1f) || packet[2]) return;
    if (!(packet[1] & 0x40) || !(packet[3] & 0x10) || !pmt) {
        packet[1] = 0x1f; packet[2] = 0xff;
        return;
    }
    size_t off = 4;
    if (packet[3] & 0x20) off += 1 + packet[4];
    if (off >= 188) { packet[1] = 0x1f; packet[2] = 0xff; return; }
    size_t original = off + 1 + packet[off];
    if (original + 8 > 188 || packet[original] != 0 || off + 17 > 188) {
        packet[1] = 0x1f; packet[2] = 0xff;
        return;
    }
    unsigned char header[8];
    memcpy(header, packet + original, sizeof(header));
    packet[off] = 0;
    size_t pos = off + 1;
    unsigned char *p = packet + pos;
    memcpy(p, header, sizeof(header));
    p[1] = (p[1] & 0xf0) | 0;
    p[2] = 13;
    p[6] = p[7] = 0;
    p[8] = (unsigned char)(service >> 8);
    p[9] = (unsigned char)service;
    p[10] = 0xe0 | (pmt >> 8);
    p[11] = (unsigned char)pmt;
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < 12; i++) {
        crc ^= (uint32_t)p[i] << 24;
        for (int bit = 0; bit < 8; bit++) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
    p[12] = crc >> 24; p[13] = crc >> 16; p[14] = crc >> 8; p[15] = crc;
    memset(p + 16, 0xff, 188 - pos - 16);
}

static int64_t selected_ts_read(struct session *s, char *buf, size_t size)
{
    size_t out = 0;
    while (out < size) {
        if (s->ts_packet_pos < s->ts_packet_fill) {
            size_t n = s->ts_packet_fill - s->ts_packet_pos;
            if (n > size - out) n = size - out;
            memcpy(buf + out, s->ts_packet + s->ts_packet_pos, n);
            s->ts_packet_pos += n; out += n;
            continue;
        }
        if (s->ts_packet_fill == 188) s->ts_packet_pos = s->ts_packet_fill = 0;
        if (s->ts_raw_pos == s->ts_raw_size) {
            if (out) break;
            ssize_t n = session_input_read(s, s->ts_raw, sizeof(s->ts_raw));
            if (n <= 0) return n;
            s->ts_raw_pos = 0; s->ts_raw_size = (size_t)n;
        }
        while (s->ts_raw_pos < s->ts_raw_size && s->ts_packet_fill < 188) {
            unsigned char b = s->ts_raw[s->ts_raw_pos++];
            if (!s->ts_packet_fill && b != 0x47) {
                buf[out++] = (char)b;
                if (out == size) return (int64_t)out;
                continue;
            }
            s->ts_packet[s->ts_packet_fill++] = b;
        }
        if (s->ts_packet_fill < 188) {
            if (out) break;
            continue;
        }
        ts_sideband_feed(s->sideband, s->ts_packet, 188);
        ts_select_pat(s->ts_packet, s->ts_service, (unsigned)ts_sideband_pmt_pid(s->sideband));
        s->ts_packet_pos = 0;
    }
    return (int64_t)out;
}

static int64_t stream_read(void *cookie, char *buf, uint64_t size)
{
    struct session *s = cookie;
    if (s->ts_service) return selected_ts_read(s, buf, (size_t)size);
    ssize_t n = s->recorded ? recorded_tlv_read(s->recorded, buf, (size_t)size)
              : s->tlv ? read(s->converted_fd, buf, (size_t)size)
              : session_input_read(s, buf, (size_t)size);
    if (n > 0 && !s->tlv) ts_sideband_feed(s->sideband, (const unsigned char *)buf, (size_t)n);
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
    int64_t pos = lseek(s->file_fd, offset, SEEK_SET);
    if (pos >= 0 && s->ts_service) {
        s->ts_raw_pos = s->ts_raw_size = 0;
        s->ts_packet_pos = s->ts_packet_fill = 0;
        ts_sideband_catch_up(s->sideband, s->ts_service);
    }
    return pos;
}

static int64_t stream_size(void *cookie)
{
    return ((struct session *)cookie)->file_size;
}

static int stream_open(void *user, char *uri, mpv_stream_cb_info *info)
{
    (void)uri;
    info->cookie = user;
    info->read_fn = stream_read;
    info->close_fn = stream_close;
    struct session *s = user;
    if (s->recorded) info->cancel_fn = stream_cancel;
    if (s->file_fd >= 0 && !s->tlv) {
        info->seek_fn = stream_seek;
        info->size_fn = stream_size;
    }
    return 0;
}

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

struct volume_ramp { double current, start, target; int64_t started; };

static void apply_volume(mpv_handle *mpv, struct volume_ramp *r, const AugmaPctlVolume *v)
{
    if (!mpv || !v || getenv("AUGMA_PLAYER_DESKTOP")) return;
    r->start = r->current;
    r->target = v->muted ? 0 : v->gain_q15 > 32768 ? 1.0 : (double)v->gain_q15 / 32768.0;
    r->started = now_us();
    int unmuted = 0;
    mpv_set_property_async(mpv, 0, "mute", MPV_FORMAT_FLAG, &unmuted);
}

static void update_volume(mpv_handle *mpv, struct volume_ramp *r, int64_t now)
{
    if (r->current == r->target) return;
    double fraction = (double)(now - r->started) / 20000.0;
    if (fraction > 1.0) fraction = 1.0;
    r->current = r->start + (r->target - r->start) * fraction;
    double vol = 100.0 * cbrt(r->current);
    mpv_set_property_async(mpv, 0, "volume", MPV_FORMAT_DOUBLE, &vol);
}

static int select_program(mpv_handle *mpv, struct ts_sideband *sideband, int service)
{
    mpv_node tracks;
    if (!service) return 0;
    if (mpv_get_property(mpv, "track-list", MPV_FORMAT_NODE, &tracks) < 0) return -1;
    int video = 0, audio = 0, video_pid = ts_sideband_video_pid(sideband), audio_pid = 0;
    ts_sideband_audio(sideband, 0, &audio_pid, NULL);
    if (tracks.format == MPV_FORMAT_NODE_ARRAY) {
        for (int i = 0; i < tracks.u.list->num; i++) {
            mpv_node *track = &tracks.u.list->values[i];
            if (track->format != MPV_FORMAT_NODE_MAP) continue;
            int64_t id = 0, source = -1;
            const char *type = NULL;
            for (int j = 0; j < track->u.list->num; j++) {
                const char *key = track->u.list->keys[j];
                mpv_node *v = &track->u.list->values[j];
                if (!strcmp(key, "id") && v->format == MPV_FORMAT_INT64) id = v->u.int64;
                if (!strcmp(key, "src-id") && v->format == MPV_FORMAT_INT64) source = v->u.int64;
                if (!strcmp(key, "type") && v->format == MPV_FORMAT_STRING) type = v->u.string;
            }
            if (type && id && !strcmp(type, "video") && source == video_pid && video_pid) video = (int)id;
            if (type && id && !strcmp(type, "audio") && source == audio_pid && audio_pid) audio = (int)id;
        }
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

int run_session_worker(int control_fd, int reply_fd)
{
    AugmaCtlReader ctl_reader;
    augma_ctl_reader_init(&ctl_reader);

    AugmaCtlFrame start_frame;
    memset(&start_frame, 0, sizeof(start_frame));
    start_frame.fds[0] = start_frame.fds[1] = -1;
    for (;;) {
        int rc = augma_ctl_reader_step(&ctl_reader, control_fd, &start_frame);
        if (rc == 1) break;
        if (rc < 0) {
            augma_ctl_reader_destroy(&ctl_reader);
            if (control_fd >= 0) close(control_fd);
            return 1;
        }
        struct pollfd p = { control_fd, POLLIN, 0 };
        if (poll(&p, 1, 100) < 0 && errno != EINTR) {
            augma_ctl_reader_destroy(&ctl_reader);
            if (control_fd >= 0) close(control_fd);
            return 1;
        }
    }

    int result = 1;
    struct session s;
    memset(&s, 0, sizeof(s));
    s.converted_fd = -1;
    s.converter_input = -1;
    s.converter_control = -1;
    s.sideband_tx = s.sideband_rx = -1;
    atomic_init(&s.sideband_stopping, 0);
    s.file_fd = -1;
    s.converter = -1;

    AugmaFeed *feed = NULL;
    mpv_handle *mpv = NULL;
    struct renderer *r = NULL;
    int input_fd = -1;
    int event_fd = -1;

    uint32_t seq = start_frame.hdr.seq;
    int url = (start_frame.hdr.type == AUGMA_PCTL_PLAY_URL);
    uint8_t proto_fmt = AUGMA_STREAM_FMT_UNKNOWN;
    int service = 0;

    if (start_frame.hdr.type == AUGMA_PCTL_PLAY) {
        if (start_frame.hdr.size != sizeof(AugmaPctlPlay) ||
            (start_frame.hdr.n_fds != 1 && start_frame.hdr.n_fds != 2)) {
            augma_ctl_frame_close_fds(&start_frame);
            goto cleanup;
        }
        AugmaPctlPlay play;
        memcpy(&play, start_frame.payload, sizeof(play));
        proto_fmt = play.format;
        service = play.service_id;
        input_fd = start_frame.fds[0];
        start_frame.fds[0] = -1;
        if (start_frame.hdr.n_fds >= 2) {
            event_fd = start_frame.fds[1];
            start_frame.fds[1] = -1;
        }
        s.input = input_open_fd(input_fd, seq, reply_fd);
        if (!s.input) {
            close(input_fd);
            input_fd = -1;
            goto cleanup;
        }
    } else if (start_frame.hdr.type == AUGMA_PCTL_PLAY_URL) {
        AugmaPctlPlayUrlHdr ph;
        const char *url_str = NULL, *mime_str = NULL;
        const char *stack_hdrs[64];
        const char **hdrs = stack_hdrs;
        if (start_frame.hdr.n_fds > 1 ||
            augma_pctl_parse_play_url(start_frame.payload, start_frame.hdr.size, &ph,
                                      &url_str, &mime_str, NULL, 0) < 0) {
            augma_ctl_frame_close_fds(&start_frame);
            goto cleanup;
        }
        if (ph.n_headers > 64) {
            hdrs = malloc(sizeof(*hdrs) * ph.n_headers);
            if (!hdrs) {
                augma_ctl_frame_close_fds(&start_frame);
                goto cleanup;
            }
        }
        if (augma_pctl_parse_play_url(start_frame.payload, start_frame.hdr.size, &ph,
                                      &url_str, &mime_str, hdrs, ph.n_headers) < 0) {
            if (hdrs != stack_hdrs) free(hdrs);
            augma_ctl_frame_close_fds(&start_frame);
            goto cleanup;
        }
        proto_fmt = ph.format;
        service = ph.service_id;
        if (start_frame.hdr.n_fds >= 1) {
            event_fd = start_frame.fds[0];
            start_frame.fds[0] = -1;
        }
        s.input = input_open_url(url_str, mime_str, hdrs, ph.n_headers, seq, reply_fd);
        if (hdrs != stack_hdrs) free(hdrs);
        if (!s.input) goto cleanup;
    } else {
        augma_ctl_frame_close_fds(&start_frame);
        goto cleanup;
    }
    augma_ctl_frame_close_fds(&start_frame);

    char format[16];
    if (proto_fmt == AUGMA_STREAM_FMT_TS) strcpy(format, "ts");
    else if (proto_fmt == AUGMA_STREAM_FMT_TLV) strcpy(format, "tlv");
    else if (proto_fmt == AUGMA_STREAM_FMT_UNKNOWN) strcpy(format, "auto");
    else goto cleanup;

    struct stat input_stat;
    int live = url || fstat(input_fd, &input_stat) || !S_ISREG(input_stat.st_mode);
    s.file_fd = live ? -1 : input_fd;
    if (!live) s.file_size = input_stat.st_size;

    if (!strcmp(format, "auto")) {
        const size_t cap = 131080;
        s.prefix = malloc(cap);
        if (!s.prefix) goto cleanup;
        int detected = 0;
        while (!detected && s.prefix_size < cap) {
            ssize_t n = live
                ? input_read(s.input, s.prefix + s.prefix_size, cap - s.prefix_size)
                : pread(input_fd, s.prefix + s.prefix_size, cap - s.prefix_size, (off_t)s.prefix_size);
            if (n <= 0) break;
            s.prefix_size += (size_t)n;
            detected = input_format(s.prefix, s.prefix_size);
        }
        if (!detected) goto cleanup;
        strcpy(format, detected == 2 ? "tlv" : "ts");
        if (!live) {
            free(s.prefix);
            s.prefix = NULL;
            s.prefix_size = 0;
        }
    }

    s.tlv = !strcmp(format, "tlv");
    s.service_id = (unsigned)service;
    if (!s.tlv) s.ts_service = (unsigned)service;
    feed = augma_feed_new(0);
    if (!feed) goto cleanup;
    s.broadcast_feed = feed;
    s.sideband = ts_sideband_create(event_fd, (unsigned)service, broadcast, feed);
    if (!s.sideband) goto cleanup;
    if (s.tlv) {
        s.tlv_sideband = tlv_sideband_create(event_fd, feed);
        if (!s.tlv_sideband) goto cleanup;
    }

    if (s.tlv && !live) {
        s.recorded = recorded_tlv_open(input_fd);
        if (!s.recorded) goto cleanup;
        recorded_tlv_set_raw_callback(s.recorded, recorded_raw, s.tlv_sideband);
    } else if (s.tlv) {
        signal(SIGPIPE, SIG_IGN);
        int in[2], out[2], audio_ctl[2];
        if (pipe(in) || pipe(out) || socketpair(AF_UNIX, SOCK_DGRAM, 0, audio_ctl)) goto cleanup;
        s.converter = fork();
        if (s.converter < 0) {
            close(in[0]); close(in[1]); close(out[0]); close(out[1]); close(audio_ctl[0]); close(audio_ctl[1]);
            goto cleanup;
        }
        if (!s.converter) {
#ifdef __linux__
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() == 1) _exit(1);
#endif
            dup2(in[0], STDIN_FILENO);
            dup2(out[1], STDOUT_FILENO);
            close(in[0]); close(in[1]); close(out[0]); close(out[1]);
            close(audio_ctl[0]);
            if (audio_ctl[1] != 3) { dup2(audio_ctl[1], 3); close(audio_ctl[1]); }
            long maxfd = sysconf(_SC_OPEN_MAX);
            for (int fd = 4; fd < maxfd; fd++) close(fd);
            execlp("tlvdemux", "tlvdemux", "pipe", "--live", "--audio-control-fd", "3", "-", (char *)NULL);
            _exit(127);
        }
        close(in[0]);
        close(out[1]);
        close(audio_ctl[1]);
        s.converter_control = audio_ctl[0];
        fcntl(s.converter_control, F_SETFL, fcntl(s.converter_control, F_GETFL) | O_NONBLOCK);
        s.converter_input = in[1];
        s.converted_fd = out[0];
        int sideband_pair[2];
        if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sideband_pair)) goto cleanup;
        s.sideband_tx = sideband_pair[0];
        s.sideband_rx = sideband_pair[1];
        int sideband_buffer = 2 * 1024 * 1024;
        if (setsockopt(s.sideband_tx, SOL_SOCKET, SO_SNDBUF, &sideband_buffer, sizeof(sideband_buffer))) goto cleanup;
        if (setsockopt(s.sideband_rx, SOL_SOCKET, SO_RCVBUF, &sideband_buffer, sizeof(sideband_buffer))) goto cleanup;
        if (pthread_create(&s.sideband_thread, NULL, feed_sideband, &s)) goto cleanup;
        s.sideband_started = 1;
        if (pthread_create(&s.feeder, NULL, feed_converter, &s)) goto cleanup;
        s.feeder_started = 1;
    }

    mpv = mpv_create();
    s.mpv = mpv;
    if (!mpv) goto cleanup;
    mpv_set_option_string(mpv, "terminal", "no");
    mpv_set_option_string(mpv, "hwdec", "auto-safe");
    mpv_set_option_string(mpv, "sub-auto", "no");
    if (!getenv("AUGMA_PLAYER_DESKTOP")) mpv_set_option_string(mpv, "sid", "no");
    mpv_set_option_string(mpv, "vo", "libmpv");
    mpv_set_option_string(mpv, "keep-open", url ? "no" : "yes");
    if (getenv("AUGMA_PLAYER_DESKTOP")) {
        mpv_set_option_string(mpv, "osc", "no");
        mpv_set_option_string(mpv, "input-default-bindings", "yes");
    }
    augma_video_defaults(mpv, format);
    mpv_set_option_string(mpv, "demuxer", "lavf");
    if (live) {
        mpv_set_option_string(mpv, "demuxer-seekable-cache", "yes");
        mpv_set_option_string(mpv, "demuxer-readahead-secs", "3");
    }
    mpv_set_option_string(mpv, "rebase-start-time", s.recorded ? "yes" : "no");
    if (service && !s.tlv) mpv_set_option_string(mpv, "pause", "yes");
    if (mpv_initialize(mpv) < 0) goto cleanup;
    mpv_stream_cb_add_ro(mpv, "augma", &s, stream_open);
    r = render_create(mpv);
    if (!r) goto cleanup;
    struct recording_timeline timeline = { &s, timeline_duration, timeline_position, timeline_seek };
    if (s.recorded) render_set_timeline(r, &timeline);
    const char *load[] = { "loadfile", "augma://stream", NULL };
    mpv_command_async(mpv, 0, load);

    result = 0;
    int first = 0, stalled = 0;
    struct volume_ramp volume = { .current = 1.0, .start = 1.0, .target = 1.0 };
    int program_selected = !service || s.tlv;
    int64_t last = now_us(), clock_next = 0, scrambled_since = 0;
    struct audio_selection audio_selection = {0};
    int pending_audio = -1;
    uint16_t pending_audio_packet = 0;
    int pending_audio_confirmed = 0;
    int reported_tlv_audio_count = -1;
    int catchup_pending = 0;

    for (;;) {
        if (s.seek_pending) {
            s.seek_pending = 0;
            const char *stop[] = { "stop", NULL };
            mpv_command(mpv, stop);
            if (recorded_tlv_seek(s.recorded, s.pending_seek) < 0) {
                result = 1;
                break;
            }
            augma_feed_reset(feed, false);
            tlv_sideband_catch_up(s.tlv_sideband, (unsigned)service);
            mpv_command_async(mpv, 0, load);
        }

        AugmaCtlFrame cf;
        int crc;
        while ((crc = augma_ctl_reader_step(&ctl_reader, control_fd, &cf)) == 1) {
            switch (cf.hdr.type) {
            case AUGMA_PCTL_STOP:
                augma_ctl_frame_close_fds(&cf);
                goto done;
            case AUGMA_PCTL_VIDEO_RECT:
                if (cf.hdr.size == sizeof(AugmaVideoRectMsg)) {
                    AugmaVideoRectMsg vr;
                    memcpy(&vr, cf.payload, sizeof(vr));
                    if (vr.mode == AUGMA_VRECT_RESET) {
                        render_set_hidden(r, 0);
                        render_rect(r, 0, 0, 0, 0, 0, 0);
                    } else if (vr.mode == AUGMA_VRECT_SET) {
                        render_set_hidden(r, 0);
                        render_rect(r, (int)vr.x, (int)vr.y, (int)vr.w, (int)vr.h, (int)vr.cw, (int)vr.ch);
                    } else if (vr.mode == AUGMA_VRECT_HIDDEN) {
                        render_set_hidden(r, 1);
                    }
                }
                break;
            case AUGMA_PCTL_VOLUME:
                if (cf.hdr.size == sizeof(AugmaPctlVolume)) {
                    AugmaPctlVolume vol;
                    memcpy(&vol, cf.payload, sizeof(vol));
                    apply_volume(mpv, &volume, &vol);
                }
                break;
            case AUGMA_PCTL_AUDIO_NEXT:
                if (s.tlv) {
                    int dual = 0;
                    int count = tlv_sideband_audio(s.tlv_sideband, audio_selection.index, NULL, &dual);
                    if (pending_audio < 0 && count > 1 && (!dual || audio_selection.mode == 2)) {
                        int next = (audio_selection.index + 1) % count;
                        uint16_t packet;
                        tlv_sideband_audio(s.tlv_sideband, next, &packet, NULL);
                        if (s.recorded) recorded_tlv_select_audio(s.recorded, packet);
                        else if (write(s.converter_control, &packet, sizeof(packet)) != sizeof(packet)) break;
                        pending_audio = next;
                        pending_audio_packet = packet;
                        pending_audio_confirmed = 0;
                    } else if (pending_audio < 0) {
                        audio_next_tlv(&audio_selection, mpv, count ? dual : -1, reply_fd, seq);
                    }
                } else {
                    audio_next(&audio_selection, mpv, s.sideband, reply_fd, seq);
                }
                break;
            case AUGMA_PCTL_FEED_ATTACH:
                if (cf.hdr.n_fds == 1 && cf.fds[0] >= 0) {
                    int feed_fd = cf.fds[0];
                    cf.fds[0] = -1;
                    (void)augma_feed_attach(feed, feed_fd);
                }
                break;
            case AUGMA_PCTL_FEED_DETACH:
                augma_feed_detach(feed);
                break;
            default:
                break;
            }
            augma_ctl_frame_close_fds(&cf);
        }

        if (s.tlv) {
            uint16_t packet = 0;
            if (!pending_audio_confirmed) {
                int switched = s.recorded ? recorded_tlv_audio_switched(s.recorded, &packet) :
                    read(s.converter_control, &packet, sizeof(packet)) == sizeof(packet);
                if (switched && packet == 0xffff) { pending_audio = -1; pending_audio_confirmed = 0; }
                else if (switched) { pending_audio_packet = packet; pending_audio_confirmed = 1; }
            }
            if (pending_audio_confirmed) {
                int dual = 0;
                int count = tlv_sideband_audio(s.tlv_sideband, -1, NULL, NULL);
                int index;
                for (index = 0; index < count; index++) {
                    tlv_sideband_audio(s.tlv_sideband, index, &packet, &dual);
                    if (packet == pending_audio_packet) break;
                }
                if (index < count) {
                    audio_selection.index = index;
                    audio_selection.mode = 0;
                    mpv_set_property_string(mpv, "af", "");
                    AugmaPctlAudioStatus st = { index + 1, count };
                    (void)augma_reply_send(reply_fd, AUGMA_PCTL_AUDIO_STATUS, seq, &st, sizeof(st));
                    if (dual) audio_next_tlv(&audio_selection, mpv, dual, reply_fd, seq);
                    pending_audio = -1;
                    pending_audio_confirmed = 0;
                }
            }
        }
        if (crc < 0) goto done;



        (void)augma_feed_pump(feed);

        update_volume(mpv, &volume, now_us());
        int frame = render_dispatch(r, volume.current != volume.target ? 5 : 20);
        if (frame == -2) {
            (void)augma_reply_send(reply_fd, AUGMA_PCTL_DESKTOP_CLOSED, seq, NULL, 0);
            break;
        }
        if (frame < 0) {
            result = 1;
            break;
        }

        int64_t now = now_us();
        if (now >= clock_next) {
            if (s.tlv) {
                int count = tlv_sideband_audio(s.tlv_sideband, -1, NULL, NULL);
                if (count != reported_tlv_audio_count) {
                    AugmaPctlAudioStatus st = { count ? audio_selection.index + 1 : 0, count };
                    (void)augma_reply_send(reply_fd, AUGMA_PCTL_AUDIO_STATUS, seq, &st, sizeof(st));
                    reported_tlv_audio_count = count;
                }
            }
            double pts;
            int audio = mpv_get_property(mpv, "audio-pts", MPV_FORMAT_DOUBLE, &pts) >= 0;
            if (audio || mpv_get_property(mpv, "time-pos", MPV_FORMAT_DOUBLE, &pts) >= 0) {
                AugmaPctlClock clk;
                memset(&clk, 0, sizeof(clk));
                if (s.recorded) pts += recorded_tlv_clock_base(s.recorded);
                clk.pts_us = (int64_t)(pts * 1000000.0);
                clk.mono_us = now;
                clk.using_audio = (uint8_t)(audio ? 1 : 0);
                (void)augma_reply_send(reply_fd, AUGMA_PCTL_CLOCK, seq, &clk, sizeof(clk));
            }
            clock_next = now + 250000;
            if (live && !catchup_pending && live_catch_up(mpv)) catchup_pending = 1;
            if (live && !first) {
                uint64_t scrambled = 0, clear = 0;
                if (s.tlv && s.tlv_sideband) tlv_sideband_scrambling(s.tlv_sideband, &scrambled, &clear);
                else if (s.sideband) ts_sideband_scrambling(s.sideband, &scrambled, &clear);
                if (scrambled > 0 && clear == 0) {
                    if (!scrambled_since) scrambled_since = now;
                    if (scrambled >= 10 && now - scrambled_since >= 2500000) {
                        AugmaPctlError err;
                        memset(&err, 0, sizeof(err));
                        snprintf(err.code, sizeof(err.code), "ERR_SCRAMBLED");
                        snprintf(err.detail, sizeof(err.detail),
                                 "broadcast stream is scrambled and cannot be decrypted");
                        (void)augma_reply_send(reply_fd, AUGMA_PCTL_STREAM_ERROR, seq, &err, sizeof(err));
                        result = 0;
                        goto done;
                    }
                } else {
                    scrambled_since = 0;
                }
            }
        }

        if (frame && program_selected) {
            last = now_us();
            if (!first) {
                first = 1;
                (void)augma_reply_send(reply_fd, AUGMA_PCTL_FIRST_FRAME, seq, NULL, 0);
            }
            if (stalled) {
                stalled = 0;
                (void)augma_reply_send(reply_fd, AUGMA_PCTL_VIDEO_RESUMED, seq, NULL, 0);
            }
        } else if (live && first && !stalled && now_us() - last > 2000000) {
            stalled = 1;
            (void)augma_reply_send(reply_fd, AUGMA_PCTL_VIDEO_STALLED, seq, NULL, 0);
        }

        mpv_event *ev;
        while ((ev = mpv_wait_event(mpv, 0))->event_id != MPV_EVENT_NONE) {
            if (ev->event_id == MPV_EVENT_COMMAND_REPLY &&
                ev->reply_userdata == LIVE_CATCH_UP_REPLY && ev->error < 0)
                catchup_pending = 0;
            if (ev->event_id == MPV_EVENT_SEEK && catchup_pending) {
                catchup_pending = 0;
                augma_feed_reset(feed, false);
                if (s.tlv) tlv_sideband_catch_up(s.tlv_sideband, (unsigned)service);
                else ts_sideband_catch_up(s.sideband, (unsigned)service);
            }
            if (ev->event_id == MPV_EVENT_FILE_LOADED) {
                if (!s.tlv && select_program(mpv, s.sideband, service) < 0) {
                    result = 1;
                    goto done;
                }
                program_selected = 1;
                if (!s.tlv) {
                    audio_report_initial(&audio_selection, s.sideband, reply_fd, seq);
                } else {
                    int count = tlv_sideband_audio(s.tlv_sideband, -1, NULL, NULL);
                    AugmaPctlAudioStatus st = { count ? audio_selection.index + 1 : 0, count };
                    (void)augma_reply_send(reply_fd, AUGMA_PCTL_AUDIO_STATUS, seq, &st, sizeof(st));
                    reported_tlv_audio_count = count;
                }
                if (service && !s.tlv) {
                    int pause = 0;
                    mpv_set_property(mpv, "pause", MPV_FORMAT_FLAG, &pause);
                }
            }
            if (ev->event_id == MPV_EVENT_END_FILE) {
                mpv_event_end_file *end = ev->data;
                if (end->reason == MPV_END_FILE_REASON_STOP) continue;
                uint64_t scrambled = 0, clear = 0;
                if (live && !first) {
                    if (s.tlv && s.tlv_sideband) tlv_sideband_scrambling(s.tlv_sideband, &scrambled, &clear);
                    else if (s.sideband) ts_sideband_scrambling(s.sideband, &scrambled, &clear);
                }
                if (live && !first && scrambled > 0 && clear == 0 && !input_has_error(s.input)) {
                    AugmaPctlError err;
                    memset(&err, 0, sizeof(err));
                    snprintf(err.code, sizeof(err.code), "ERR_SCRAMBLED");
                    snprintf(err.detail, sizeof(err.detail),
                             "broadcast stream is scrambled and cannot be decrypted");
                    (void)augma_reply_send(reply_fd, AUGMA_PCTL_STREAM_ERROR, seq, &err, sizeof(err));
                    result = 0;
                    goto done;
                }
                if (end->reason == MPV_END_FILE_REASON_ERROR) result = 1;
                if (url && end->reason == MPV_END_FILE_REASON_EOF &&
                    !input_has_error(s.input) && input_bytes_received(s.input) > 0) {
                    AugmaPctlError err;
                    memset(&err, 0, sizeof(err));
                    snprintf(err.code, sizeof(err.code), "ERR_STREAM_EOF");
                    snprintf(err.detail, sizeof(err.detail), "live stream ended");
                    (void)augma_reply_send(reply_fd, AUGMA_PCTL_STREAM_ERROR, seq, &err, sizeof(err));
                } else if (live && first && !stalled) {
                    (void)augma_reply_send(reply_fd, AUGMA_PCTL_VIDEO_STALLED, seq, NULL, 0);
                }
                goto done;
            }
        }
    }

done:
cleanup:
    if (r) render_destroy(r);
    if (!s.recorded && s.converter > 0) {
        kill(s.converter, SIGTERM);
        atomic_store(&s.sideband_stopping, 1);
        if (event_fd >= 0) shutdown(event_fd, SHUT_WR);
        if (s.sideband_tx >= 0) shutdown(s.sideband_tx, SHUT_WR);
        if (s.sideband_rx >= 0) shutdown(s.sideband_rx, SHUT_RD);
        if (s.feeder_started) {
            pthread_cancel(s.feeder);
            pthread_join(s.feeder, NULL);
        }
        if (s.sideband_started) pthread_join(s.sideband_thread, NULL);
        if (s.sideband_tx >= 0) close(s.sideband_tx);
        if (s.sideband_rx >= 0) close(s.sideband_rx);
        if (s.converter_input >= 0) close(s.converter_input);
        if (s.converter_control >= 0) close(s.converter_control);
        while (waitpid(s.converter, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (mpv) mpv_terminate_destroy(mpv);
    if (s.recorded) recorded_tlv_close(s.recorded);
    else if (s.converted_fd >= 0) close(s.converted_fd);
    if (s.tlv_sideband) tlv_sideband_destroy(s.tlv_sideband);
    if (s.sideband) ts_sideband_destroy(s.sideband);
    if (feed) augma_feed_free(feed);
    if (s.input) input_close(s.input);
    free(s.prefix);
    if (event_fd >= 0) close(event_fd);
    augma_ctl_reader_destroy(&ctl_reader);
    if (control_fd >= 0) close(control_fd);
    return result;
}
