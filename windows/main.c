#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wininet.h>
#include <mpv/client.h>
#include <mpv/stream_cb.h>
#include "../src/recorded_tlv.h"
#include "../src/render_desktop.h"
#include "../src/render.h"
#include "../src/sideband.h"
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mpv_handle *(*create_mpv)(void);
static int (*initialize_mpv)(mpv_handle *);
static int (*option_mpv)(mpv_handle *, const char *, const char *);
static int (*command_mpv)(mpv_handle *, const char **);
static mpv_event *(*event_mpv)(mpv_handle *, double);
static void (*destroy_mpv)(mpv_handle *);
static int (*stream_add)(mpv_handle *, const char *, void *, mpv_stream_cb_open_ro_fn);
static int (*get_property)(mpv_handle *, const char *, mpv_format, void *);
static int (*set_property)(mpv_handle *, const char *, const char *);
static void (*free_node)(mpv_node *);
static mpv_handle *player;
static CRITICAL_SECTION lock;
static CRITICAL_SECTION recording_lock;
static CRITICAL_SECTION converter_lock;
static CRITICAL_SECTION ts_lock;
static struct ts_sideband *active_ts;
static int ts_audio_index, ts_audio_mode;
static struct converter *active_converter;
static struct recorded_tlv *recording;
static double recording_base;
static int seeking;
static int recorded_audio_mode;
static unsigned long sequence;
static volatile LONG stopping;
static volatile LONG render_stopping;
static volatile LONG live_session;
static HANDLE render_thread;
static HANDLE render_ready;
static int render_ready_result;
static HINTERNET pending_net, pending_source;
static unsigned char pending_prefix[131080];
static DWORD pending_length;
static unsigned long pending_url_sequence;
static volatile LONG stream_error_sequence;

struct url_input { HINTERNET net, source; unsigned char prefix[131080]; DWORD length, offset; struct ts_sideband *ts; unsigned long seq; volatile LONG cancelled, reported; };
static struct ts_sideband *new_ts(void)
{
    struct ts_sideband *ts = ts_sideband_create(-1, 0, NULL, NULL);
    EnterCriticalSection(&ts_lock);
    active_ts = ts; ts_audio_index = ts_audio_mode = 0;
    LeaveCriticalSection(&ts_lock);
    return ts;
}
static void close_ts(struct ts_sideband *ts)
{
    if (!ts) return;
    EnterCriticalSection(&ts_lock);
    if (active_ts == ts) active_ts = NULL;
    ts_sideband_destroy(ts);
    LeaveCriticalSection(&ts_lock);
}
static struct url_input *take_url(void)
{
    struct url_input *u = calloc(1, sizeof(*u));
    u->net = pending_net; u->source = pending_source;
    u->seq = pending_url_sequence;
    u->length = pending_length; memcpy(u->prefix, pending_prefix, pending_length);
    pending_net = pending_source = NULL; pending_length = 0;
    return u;
}
static int64_t url_read(void *arg, char *buf, uint64_t size)
{
    struct url_input *u = arg; DWORD n;
    if (u->offset < u->length) {
        n = u->length - u->offset; if (n > size) n = (DWORD)size;
        memcpy(buf, u->prefix + u->offset, n); u->offset += n;
        if (u->ts) ts_sideband_feed(u->ts, (const uint8_t *)buf, n);
        return n;
    }
    if (!InternetReadFile(u->source, buf, size > 65536 ? 65536 : (DWORD)size, &n)) {
        DWORD error = GetLastError();
        if (!InterlockedCompareExchange(&u->cancelled, 0, 0) && !InterlockedExchange(&u->reported, 1)) {
            InterlockedExchange(&stream_error_sequence, (LONG)u->seq);
            printf("STREAM_ERROR %lu ERR_STREAM_OPEN Windows error %lu\n", u->seq, (unsigned long)error); fflush(stdout);
        }
        return -1;
    }
    if (!n && !InterlockedCompareExchange(&u->cancelled, 0, 0) && !InterlockedExchange(&u->reported, 1)) {
        InterlockedExchange(&stream_error_sequence, (LONG)u->seq);
        printf("STREAM_ERROR %lu ERR_STREAM_EOF live stream ended\n", u->seq); fflush(stdout);
    }
    if (u->ts && n) ts_sideband_feed(u->ts, (const uint8_t *)buf, n);
    return n;
}
static void url_close(void *arg)
{
    struct url_input *u = arg; close_ts(u->ts); if (u->source) InternetCloseHandle(u->source); InternetCloseHandle(u->net); free(u);
}
static void url_cancel(void *arg) { struct url_input *u = arg; InterlockedExchange(&u->cancelled, 1); InternetCloseHandle(u->source); u->source = NULL; }
static int url_open_stream(void *unused, char *uri, mpv_stream_cb_info *info)
{
    (void)unused; (void)uri;
    struct url_input *u = take_url(); u->ts = new_ts();
    info->cookie = u; info->read_fn = url_read; info->close_fn = url_close; info->cancel_fn = url_cancel;
    return 0;
}

struct ts_file { HANDLE handle; struct ts_sideband *ts; };
static int64_t ts_file_read(void *cookie, char *buf, uint64_t size)
{
    struct ts_file *f = cookie; DWORD n;
    if (!ReadFile(f->handle, buf, size > 65536 ? 65536 : (DWORD)size, &n, NULL)) return -1;
    if (n) ts_sideband_feed(f->ts, (const uint8_t *)buf, n);
    return n;
}
static int64_t ts_file_seek(void *cookie, int64_t offset)
{
    struct ts_file *f = cookie; LARGE_INTEGER pos, result; pos.QuadPart = offset;
    if (!SetFilePointerEx(f->handle, pos, &result, FILE_BEGIN)) return -1;
    ts_sideband_catch_up(f->ts, 0);
    return result.QuadPart;
}
static int64_t ts_file_size(void *cookie)
{
    LARGE_INTEGER size; struct ts_file *f = cookie;
    return GetFileSizeEx(f->handle, &size) ? size.QuadPart : -1;
}
static void ts_file_close(void *cookie)
{
    struct ts_file *f = cookie; close_ts(f->ts); CloseHandle(f->handle); free(f);
}
static int ts_file_open(void *unused, char *uri, mpv_stream_cb_info *info)
{
    (void)unused; const char *path = strstr(uri, "://"); wchar_t wide[8192];
    if (!path || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path + 3, -1, wide, 8192)) return MPV_ERROR_LOADING_FAILED;
    HANDLE h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return MPV_ERROR_LOADING_FAILED;
    struct ts_file *f = calloc(1, sizeof(*f)); f->handle = h; f->ts = new_ts();
    info->cookie = f; info->read_fn = ts_file_read; info->seek_fn = ts_file_seek;
    info->size_fn = ts_file_size; info->close_fn = ts_file_close;
    return 0;
}

static void ts_next_audio(void)
{
    EnterCriticalSection(&ts_lock);
    if (!active_ts) { LeaveCriticalSection(&ts_lock); return; }
    int pid = 0, dual = 0;
    int total = ts_sideband_audio(active_ts, ts_audio_index, &pid, &dual);
    if (dual && ts_audio_mode < 2) ts_audio_mode++;
    else if (total > 1) {
        int index = (ts_audio_index + 1) % total;
        ts_sideband_audio(active_ts, index, &pid, &dual);
        mpv_node list;
        if (get_property(player, "track-list", MPV_FORMAT_NODE, &list) >= 0) {
            int target = -1;
            if (list.format == MPV_FORMAT_NODE_ARRAY) for (int i = 0; i < list.u.list->num; i++) {
                mpv_node *item = &list.u.list->values[i]; int id = -1, src = -1, audio = 0;
                if (item->format != MPV_FORMAT_NODE_MAP) continue;
                for (int j = 0; j < item->u.list->num; j++) {
                    const char *key = item->u.list->keys[j]; mpv_node *v = &item->u.list->values[j];
                    if (!strcmp(key, "id") && v->format == MPV_FORMAT_INT64) id = (int)v->u.int64;
                    if (!strcmp(key, "src-id") && v->format == MPV_FORMAT_INT64) src = (int)v->u.int64;
                    if (!strcmp(key, "type") && v->format == MPV_FORMAT_STRING) audio = !strcmp(v->u.string, "audio");
                }
                if (audio && src == pid) { target = id; break; }
            }
            free_node(&list);
            if (target >= 0) {
                char id[16]; snprintf(id, sizeof(id), "%d", target);
                if (set_property(player, "aid", id) >= 0) { ts_audio_index = index; ts_audio_mode = dual ? 1 : 0; printf("AUDIO %d %d\n", index + 1, total); }
            }
        }
    } else if (dual) ts_audio_mode = 0;
    const char *filter = ts_audio_mode == 1 ? "lavfi=[pan=stereo|c0=c0|c1=c0]" : ts_audio_mode == 2 ? "lavfi=[pan=stereo|c0=c1|c1=c1]" : "";
    set_property(player, "af", filter);
    if (dual) printf("MONO %d\n", ts_audio_mode);
    fflush(stdout);
    LeaveCriticalSection(&ts_lock);
}

static int detect_format(const unsigned char *data, DWORD n)
{
    for (DWORD i = 0; i + 376 < n; i++) {
        if (data[i] == 0x47 && data[i+188] == 0x47 && data[i+376] == 0x47) return 0;
        if (data[i] == 0x7f && (data[i+1] == 1 || data[i+1] == 2 || data[i+1] == 3 || data[i+1] == 0xfe || data[i+1] == 0xff)) {
            DWORD next = i + 4 + ((DWORD)data[i+2] << 8) + data[i+3];
            if (next + 1 < n && data[next] == 0x7f && (data[next+1] == 1 || data[next+1] == 2 || data[next+1] == 3 || data[next+1] == 0xfe || data[next+1] == 0xff)) return 1;
        }
    }
    return -1;
}

static int detect_tlv(const char *name, int url, unsigned long seq)
{
    wchar_t path[8192]; unsigned char data[131080]; DWORD n = 0;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, path, 8192)) return -1;
    if (url) {
        HINTERNET net = InternetOpenW(L"augma-player", INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
        if (!net) { printf("STREAM_ERROR %lu ERR_TUNER_UNREACHABLE Windows error %lu\n", seq, (unsigned long)GetLastError()); fflush(stdout); return -2; }
        HINTERNET source = InternetOpenUrlW(net, path, NULL, 0, INTERNET_FLAG_NO_CACHE_WRITE, 0);
        if (!source) { DWORD error = GetLastError(); InternetCloseHandle(net); printf("STREAM_ERROR %lu ERR_TUNER_UNREACHABLE Windows error %lu\n", seq, (unsigned long)error); fflush(stdout); return -2; }
        DWORD status = 0, status_size = sizeof(status);
        if (HttpQueryInfoW(source, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &status_size, NULL) && status >= 400) {
            InternetCloseHandle(source); InternetCloseHandle(net);
            const char *code = status == 503 ? "ERR_NO_TUNER_AVAILABLE" : status == 404 ? "ERR_CH_NOT_FOUND" : "ERR_TUNER_HTTP";
            printf("STREAM_ERROR %lu %s HTTP %lu\n", seq, code, (unsigned long)status); fflush(stdout); return -2;
        }
        BOOL ok = TRUE; DWORD got; int detected = -1;
        while (n < sizeof(data) && detected < 0 && (ok = InternetReadFile(source, data + n, sizeof(data) - n, &got)) && got) {
            n += got;
            detected = detect_format(data, n);
        }
        if (!ok) { DWORD error = GetLastError(); InternetCloseHandle(source); InternetCloseHandle(net); printf("STREAM_ERROR %lu ERR_STREAM_OPEN Windows error %lu\n", seq, (unsigned long)error); fflush(stdout); return -2; }
        if (!n) { InternetCloseHandle(source); InternetCloseHandle(net); printf("STREAM_ERROR %lu ERR_NO_SIGNAL no broadcast data received from tuner\n", seq); fflush(stdout); return -2; }
        if (detected < 0) { InternetCloseHandle(source); InternetCloseHandle(net); printf("STREAM_ERROR %lu ERR_STREAM_FORMAT_UNSUPPORTED unrecognized transport stream\n", seq); fflush(stdout); return -2; }
        pending_net = net; pending_source = source; pending_length = n; pending_url_sequence = seq;
        memcpy(pending_prefix, data, n);
        return detected;
    } else {
        int fd = _wopen(path, _O_RDONLY | _O_BINARY);
        if (fd < 0) return -1;
        int r = _read(fd, data, sizeof(data)); _close(fd);
        if (r < 0) return -1;
        n = (DWORD)r;
    }
    return detect_format(data, n);
}

static double timeline_duration(void *ctx) { (void)ctx; return recording ? recorded_tlv_duration(recording) : 0; }
static double timeline_position(void *ctx) { (void)ctx; double pos = 0; get_property(player, "time-pos", MPV_FORMAT_DOUBLE, &pos); return recording_base + pos; }
static void timeline_seek(void *ctx, double seconds)
{
    (void)ctx; char value[64]; snprintf(value, sizeof(value), "%.6f", seconds);
    const char *cmd[] = {"script-message", "augma-recorded-seek", value, NULL}; command_mpv(player, cmd);
}
static DWORD WINAPI render_window(void *unused)
{
    (void)unused;
    struct desktop_renderer *r = desktop_create(player);
    render_ready_result = r != NULL;
    SetEvent(render_ready);
    if (!r) { fprintf(stderr, "desktop renderer initialization failed\n"); return 1; }
    if (recording) {
        struct recording_timeline timeline = {NULL, timeline_duration, timeline_position, timeline_seek};
        desktop_set_timeline(r, &timeline);
    }
    int first = 0, stalled = 0;
    ULONGLONG last_frame = GetTickCount64();
    while (!InterlockedCompareExchange(&render_stopping, 0, 0)) {
        int result = desktop_dispatch(r, 20);
        if (result > 0) {
            last_frame = GetTickCount64();
            EnterCriticalSection(&lock);
            if (sequence && !first) { printf("FIRST_FRAME %lu\n", sequence); fflush(stdout); }
            if (sequence && stalled) { printf("VIDEO_RESUMED %lu\n", sequence); fflush(stdout); }
            LeaveCriticalSection(&lock); first = 1; stalled = 0;
        } else if (first && InterlockedCompareExchange(&live_session, 0, 0)) {
            int paused = 0;
            if (get_property(player, "pause", MPV_FORMAT_FLAG, &paused) >= 0 && paused) last_frame = GetTickCount64();
            else if (!stalled && GetTickCount64() - last_frame >= 2000) {
                EnterCriticalSection(&lock);
                if (sequence) { printf("VIDEO_STALLED %lu\n", sequence); fflush(stdout); stalled = 1; }
                LeaveCriticalSection(&lock);
            }
        }
        if (result == -2) {
            EnterCriticalSection(&lock);
            if (sequence) { printf("CLOSED %lu\n", sequence); fflush(stdout); sequence = 0; }
            LeaveCriticalSection(&lock);
            const char *cmd[] = {"stop", NULL}; mpv_command_async(player, 0, cmd);
            break;
        }
        if (result < 0) { fprintf(stderr, "desktop renderer failed: %d\n", result); break; }
    }
    desktop_destroy(r);
    return 0;
}

static int64_t recording_read(void *cookie, char *buf, uint64_t size)
{
    EnterCriticalSection(&recording_lock);
    int64_t n = recorded_tlv_read(cookie, buf, (size_t)size);
    LeaveCriticalSection(&recording_lock);
    return n;
}
static void recording_close_stream(void *cookie) { (void)cookie; }
static void recording_cancel(void *cookie) { recorded_tlv_interrupt(cookie); }
static int recording_open_stream(void *unused, char *uri, mpv_stream_cb_info *info)
{
    (void)unused; (void)uri;
    info->cookie = recording; info->read_fn = recording_read;
    info->close_fn = recording_close_stream; info->cancel_fn = recording_cancel;
    return recording ? 0 : MPV_ERROR_LOADING_FAILED;
}

struct converter { HANDLE process, output, input, feeder, audio_control, audio_status; struct url_input *url; int dual, audio_mode, pending; };

static DWORD WINAPI feed_url(void *arg)
{
    struct converter *c = arg;
    char bytes[32768]; DWORD n, written;
    int64_t count;
    while ((count = url_read(c->url, bytes, sizeof(bytes))) > 0) {
        n = (DWORD)count;
        DWORD pos = 0;
        while (pos < n && WriteFile(c->input, bytes + pos, n - pos, &written, NULL)) pos += written;
        if (pos < n) break;
    }
    CloseHandle(c->input); c->input = NULL;
    return 0;
}

static int64_t converter_read(void *arg, char *buf, uint64_t size)
{
    struct converter *c = arg; DWORD n;
    return ReadFile(c->output, buf, size > 65536 ? 65536 : (DWORD)size, &n, NULL) ? n : 0;
}

static void converter_cancel(void *arg)
{
    struct converter *c = arg;
    TerminateProcess(c->process, 0);
    CancelIoEx(c->output, NULL);
}

static void converter_close(void *arg)
{
    struct converter *c = arg;
    EnterCriticalSection(&converter_lock);
    if (active_converter == c) active_converter = NULL;
    if (c->audio_control) CloseHandle(c->audio_control);
    if (c->audio_status) CloseHandle(c->audio_status);
    LeaveCriticalSection(&converter_lock);
    CloseHandle(c->output);
    TerminateProcess(c->process, 0);
    if (c->url) url_cancel(c->url);
    if (c->feeder) { WaitForSingleObject(c->feeder, INFINITE); CloseHandle(c->feeder); }
    if (c->url) url_close(c->url);
    CloseHandle(c->process);
    free(c);
}

static int converter_open(void *unused, char *uri, mpv_stream_cb_info *info)
{
    (void)unused;
    const char *source_utf8 = strstr(uri, "://");
    if (!source_utf8) return MPV_ERROR_LOADING_FAILED;
    source_utf8 += 3;
    int tlv_url = !strncmp(source_utf8, "url/", 4);
    source_utf8 += tlv_url ? 4 : 5;
    wchar_t source[8192];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, source_utf8, -1, source, 8192)) return MPV_ERROR_LOADING_FAILED;
    struct converter *c = calloc(1, sizeof(*c));
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE output_write, input_read = NULL, audio_read = NULL, status_write = NULL;
    if (!CreatePipe(&c->output, &output_write, &sa, 0)) { free(c); return MPV_ERROR_LOADING_FAILED; }
    SetHandleInformation(c->output, HANDLE_FLAG_INHERIT, 0);
    if (tlv_url) {
        c->url = take_url();
        if (!c->url->source || !CreatePipe(&input_read, &c->input, &sa, 0)) { CloseHandle(output_write); converter_close(c); return MPV_ERROR_LOADING_FAILED; }
        SetHandleInformation(c->input, HANDLE_FLAG_INHERIT, 0);
        if (!CreatePipe(&audio_read, &c->audio_control, &sa, 0)) { CloseHandle(input_read); CloseHandle(output_write); converter_close(c); return MPV_ERROR_LOADING_FAILED; }
        SetHandleInformation(c->audio_control, HANDLE_FLAG_INHERIT, 0);
        if (!CreatePipe(&c->audio_status, &status_write, &sa, 0)) { CloseHandle(audio_read); CloseHandle(input_read); CloseHandle(output_write); converter_close(c); return MPV_ERROR_LOADING_FAILED; }
        SetHandleInformation(c->audio_status, HANDLE_FLAG_INHERIT, 0);
    }
    wchar_t command[16384];
    if (tlv_url) swprintf(command, 16384, L"tlvdemux.exe pipe --live --audio-control-handle %llu --audio-status-handle %llu -", (unsigned long long)(uintptr_t)audio_read, (unsigned long long)(uintptr_t)status_write);
    else swprintf(command, 16384, L"tlvdemux.exe pipe \"%ls\"", source);
    STARTUPINFOW si = { .cb = sizeof(si), .dwFlags = STARTF_USESTDHANDLES,
        .hStdInput = tlv_url ? input_read : GetStdHandle(STD_INPUT_HANDLE),
        .hStdOutput = output_write, .hStdError = GetStdHandle(STD_ERROR_HANDLE) };
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessW(NULL, command, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(output_write); if (input_read) CloseHandle(input_read); if (audio_read) CloseHandle(audio_read); if (status_write) CloseHandle(status_write);
    if (!ok) { converter_close(c); return MPV_ERROR_LOADING_FAILED; }
    CloseHandle(pi.hThread); c->process = pi.hProcess;
    EnterCriticalSection(&converter_lock);
    active_converter = c;
    LeaveCriticalSection(&converter_lock);
    if (tlv_url) c->feeder = CreateThread(NULL, 0, feed_url, c, 0, NULL);
    info->cookie = c; info->read_fn = converter_read; info->close_fn = converter_close;
    info->cancel_fn = converter_cancel;
    return 0;
}

static DWORD WINAPI events(void *unused)
{
    (void)unused;
    while (!InterlockedCompareExchange(&stopping, 0, 0)) {
        mpv_event *event = event_mpv(player, 0.1);
        EnterCriticalSection(&lock);
        EnterCriticalSection(&converter_lock);
        if (active_converter && active_converter->audio_status) {
            DWORD available = 0, n = 0;
            uint16_t status[4];
            while (PeekNamedPipe(active_converter->audio_status, NULL, 0, NULL, &available, NULL) && available >= sizeof(status) &&
                   ReadFile(active_converter->audio_status, status, sizeof(status), &n, NULL) && n == sizeof(status)) {
                if (status[1] & 16) { active_converter->pending = 0; continue; }
                active_converter->dual = (status[1] & 1) != 0;
                printf("AUDIO %u %u\n", status[2], status[3]);
                if ((active_converter->pending && (status[1] & 4)) || (status[1] & 8)) {
                    active_converter->pending = 0;
                    active_converter->audio_mode = active_converter->dual && !(status[1] & 2) ? 1 : 0;
                    set_property(player, "af", active_converter->audio_mode ? "lavfi=[pan=stereo|c0=c0|c1=c0]" : "");
                    if (active_converter->dual) printf("MONO %d\n", active_converter->audio_mode);
                }
                fflush(stdout);
            }
        }
        LeaveCriticalSection(&converter_lock);
        if (recording) {
            uint16_t packet;
            if (recorded_tlv_audio_switched(recording, &packet)) {
                recorded_audio_mode = recorded_tlv_audio_is_dual(recording) ? 1 : 0;
                set_property(player, "af", recorded_audio_mode ? "lavfi=[pan=stereo|c0=c0|c1=c0]" : "");
                unsigned index, count;
                if (recorded_tlv_audio_status(recording, &index, &count)) printf("AUDIO %u %u\n", index, count);
                if (recorded_audio_mode) printf("MONO %d\n", recorded_audio_mode);
                fflush(stdout);
            }
        }
        if (event->event_id == MPV_EVENT_FILE_LOADED && sequence) {
            printf("OPEN %lu\n", sequence);
            fflush(stdout);
        }
        if (event->event_id == MPV_EVENT_END_FILE) {
            mpv_event_end_file *end = event->data;
            if (seeking && end->reason == MPV_END_FILE_REASON_STOP) {
                seeking = 0;
                LeaveCriticalSection(&lock);
                continue;
            }
            if (sequence && end->reason == MPV_END_FILE_REASON_ERROR &&
                (unsigned long)InterlockedCompareExchange(&stream_error_sequence, 0, 0) != sequence) {
                fprintf(stderr, "mpv end-file error %d\n", end->error);
                printf("ERROR %lu\n", sequence);
            }
            if (sequence) printf("CLOSED %lu\n", sequence);
            InterlockedExchange(&render_stopping, 1);
            sequence = 0;
            fflush(stdout);
        }
        if (event->event_id == MPV_EVENT_CLIENT_MESSAGE && recording) {
            mpv_event_client_message *message = event->data;
            if (message->num_args == 2 && !strcmp(message->args[0], "augma-recorded-seek")) {
                double target = strtod(message->args[1], NULL);
                const char *stop[] = {"stop", NULL};
                seeking = 1; command_mpv(player, stop);
                EnterCriticalSection(&recording_lock);
                int result = recorded_tlv_seek(recording, target);
                recording_base = recorded_tlv_position_base(recording);
                LeaveCriticalSection(&recording_lock);
                if (!result) { const char *load[] = {"loadfile", "augmarecord://file", "replace", NULL}; command_mpv(player, load); }
            }
        }
        if (recording && recorded_tlv_seek_ready(recording) == 1) {
            double pos = 0; char value[64];
            snprintf(value, sizeof(value), "%.6f", recorded_tlv_duration(recording));
            set_property(player, "user-data/augma-recording/duration", value);
            get_property(player, "time-pos", MPV_FORMAT_DOUBLE, &pos);
            snprintf(value, sizeof(value), "%.6f", recording_base + pos);
            set_property(player, "user-data/augma-recording/position", value);
        }
        if (event->event_id == MPV_EVENT_SHUTDOWN && sequence) {
            printf("CLOSED %lu\n", sequence);
            sequence = 0;
            fflush(stdout);
        }
        LeaveCriticalSection(&lock);
    }
    return 0;
}

int main(void)
{
    HMODULE dll = LoadLibraryW(L"libmpv-2.dll");
    if (!dll) { fprintf(stderr, "libmpv-2.dll is required\n"); return 1; }
#define LOAD(name, symbol) do { *(FARPROC *)&name = GetProcAddress(dll, symbol); if (!name) return 1; } while (0)
    LOAD(create_mpv, "mpv_create");
    LOAD(initialize_mpv, "mpv_initialize");
    LOAD(option_mpv, "mpv_set_option_string");
    LOAD(command_mpv, "mpv_command");
    LOAD(event_mpv, "mpv_wait_event");
    LOAD(destroy_mpv, "mpv_terminate_destroy");
    LOAD(stream_add, "mpv_stream_cb_add_ro");
    LOAD(get_property, "mpv_get_property");
    LOAD(set_property, "mpv_set_property_string");
    LOAD(free_node, "mpv_free_node_contents");
    player = create_mpv();
    if (!player) return 1;
    option_mpv(player, "terminal", "no");
    option_mpv(player, "force-window", "no");
    option_mpv(player, "osc", "no");
    option_mpv(player, "load-scripts", "yes");
    option_mpv(player, "input-default-bindings", "yes");
    option_mpv(player, "input-vo-keyboard", "yes");
    option_mpv(player, "window-dragging", "yes");
    option_mpv(player, "autofit-larger", "90%x90%");
    option_mpv(player, "keepaspect-window", "yes");
    option_mpv(player, "hwdec", "auto-safe");
    option_mpv(player, "vo", "libmpv");
    if (initialize_mpv(player) < 0) return 1;
    if (stream_add(player, "augmatlv", NULL, converter_open) < 0) return 1;
    if (stream_add(player, "augmaurl", NULL, url_open_stream) < 0) return 1;
    if (stream_add(player, "augmarecord", NULL, recording_open_stream) < 0) return 1;
    if (stream_add(player, "augmats", NULL, ts_file_open) < 0) return 1;
    InitializeCriticalSection(&lock);
    InitializeCriticalSection(&recording_lock);
    InitializeCriticalSection(&converter_lock);
    InitializeCriticalSection(&ts_lock);
    render_ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE thread = CreateThread(NULL, 0, events, NULL, 0, NULL);
    if (!thread) return 1;
    char line[8192];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        unsigned long seq;
        int offset = 0;
        char format[8];
        int is_url = !strncmp(line, "PLAYURL ", 8);
        int is_file = !strncmp(line, "PLAYFILE ", 9);
        if ((is_url || is_file) && sscanf(line + (is_url ? 8 : 9), "%lu %7s %n", &seq, format, &offset) == 2 && offset) {
            offset += is_url ? 8 : 9;
            if (!strcmp(format, "auto")) {
                int detected = detect_tlv(line + offset, is_url, seq);
                if (detected < 0) { if (detected == -1) { printf("ERROR %lu\n", seq); fflush(stdout); } continue; }
                strcpy(format, detected ? "tlv" : "ts");
            } else if (is_url) {
                int detected = detect_tlv(line + offset, 1, seq);
                if (detected < 0) { if (detected == -1) { printf("ERROR %lu\n", seq); fflush(stdout); } continue; }
                if ((detected == 1) != (!strcmp(format, "tlv"))) {
                    InternetCloseHandle(pending_source); InternetCloseHandle(pending_net);
                    pending_source = pending_net = NULL; pending_length = 0;
                    printf("STREAM_ERROR %lu ERR_STREAM_FORMAT_UNSUPPORTED stream format does not match request\n", seq); fflush(stdout);
                    continue;
                }
            }
            if (render_thread) { InterlockedExchange(&render_stopping, 1); WaitForSingleObject(render_thread, INFINITE); CloseHandle(render_thread); render_thread = NULL; }
            EnterCriticalSection(&lock);
            sequence = seq;
            printf("READY %lu\n", seq); fflush(stdout);
            const char *filter[] = {"set", "vf", !strcmp(format, "ts") ? "lavfi=[yadif=mode=1:parity=-1:deint=1]" : "", NULL};
            command_mpv(player, filter);
            char uri[8250];
            snprintf(uri, sizeof(uri), "augmatlv://%s/%s", is_url ? "url" : "file", line + offset);
            if (is_file && !strcmp(format, "tlv")) {
                wchar_t path[8192];
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line + offset, -1, path, 8192);
                int file = _wopen(path, _O_RDONLY | _O_BINARY);
                recording = recorded_tlv_open(file);
                _close(file);
                recording_base = 0;
                recorded_audio_mode = 0;
            } else recording = NULL;
            InterlockedExchange(&render_stopping, 0);
            InterlockedExchange(&live_session, is_url);
            render_thread = CreateThread(NULL, 0, render_window, NULL, 0, NULL);
            WaitForSingleObject(render_ready, INFINITE);
            if (!render_ready_result) {
                printf("ERROR %lu\n", seq); fflush(stdout);
                LeaveCriticalSection(&lock); continue;
            }
            char ts_uri[8250];
            snprintf(ts_uri, sizeof(ts_uri), "augmats://%s", line + offset);
            const char *args[] = {"loadfile", recording ? "augmarecord://file" : !strcmp(format, "tlv") ? uri : is_url && pending_source ? "augmaurl://stream" : ts_uri, "replace", NULL};
            if (command_mpv(player, args) < 0) { printf("ERROR %lu\n", seq); fflush(stdout); }
            LeaveCriticalSection(&lock);
        } else if (sscanf(line, "STOP %lu", &seq) == 1) {
            EnterCriticalSection(&lock);
            sequence = 0;
            const char *args[] = {"stop", NULL}; command_mpv(player, args);
            printf("READY %lu\n", seq); fflush(stdout);
            LeaveCriticalSection(&lock);
        } else if (!strcmp(line, "AUDIO_NEXT")) {
            EnterCriticalSection(&lock);
            if (recording) {
                int dual = recorded_tlv_audio_is_dual(recording);
                if (dual && recorded_audio_mode < 2) {
                    recorded_audio_mode++;
                    set_property(player, "af", recorded_audio_mode == 1 ? "lavfi=[pan=stereo|c0=c0|c1=c0]" : "lavfi=[pan=stereo|c0=c1|c1=c1]");
                    printf("MONO %d\n", recorded_audio_mode); fflush(stdout);
                } else if (!recorded_tlv_next_audio(recording) && dual) {
                    recorded_audio_mode = 0;
                    set_property(player, "af", "");
                    printf("MONO 0\n"); fflush(stdout);
                }
            }
            else {
                EnterCriticalSection(&converter_lock);
                if (active_converter && active_converter->audio_control) {
                    if (!active_converter->pending && active_converter->dual && active_converter->audio_mode < 2) {
                        active_converter->audio_mode++;
                        set_property(player, "af", active_converter->audio_mode == 1 ? "lavfi=[pan=stereo|c0=c0|c1=c0]" : "lavfi=[pan=stereo|c0=c1|c1=c1]");
                        printf("MONO %d\n", active_converter->audio_mode); fflush(stdout);
                    } else if (!active_converter->pending) {
                        uint16_t command = 0xffff;
                        DWORD written;
                        if (WriteFile(active_converter->audio_control, &command, sizeof(command), &written, NULL) && written == sizeof(command))
                            active_converter->pending = 1;
                    }
                } else ts_next_audio();
                LeaveCriticalSection(&converter_lock);
            }
            LeaveCriticalSection(&lock);
        }
    }
    InterlockedExchange(&stopping, 1);
    InterlockedExchange(&render_stopping, 1);
    if (render_thread) { WaitForSingleObject(render_thread, INFINITE); CloseHandle(render_thread); }
    CloseHandle(render_ready);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    destroy_mpv(player);
    DeleteCriticalSection(&lock);
    DeleteCriticalSection(&converter_lock);
    DeleteCriticalSection(&ts_lock);
    FreeLibrary(dll);
    return 0;
}
