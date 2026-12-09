#ifndef _WIN32
#include "transport.h"
#include <augma/protocol/ctl.h>
#include <augma/protocol/player_ctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <signal.h>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <deque>

struct Transport::Impl {
    int fd = -1;
    int events = -1;
    pid_t pid = -1;
    uint32_t seq = 0;
    AugmaCtlReader reader;
    std::deque<std::string> queue;

    Impl() { augma_ctl_reader_init(&reader); }
    ~Impl() { augma_ctl_reader_destroy(&reader); }
};

Transport::Transport() : p(new Impl) {}

Transport::~Transport() {
    if (p->pid > 0) {
        kill(p->pid, SIGTERM);
        while (waitpid(p->pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
    if (p->fd >= 0) close(p->fd);
    if (p->events >= 0) close(p->events);
    delete p;
}

bool Transport::start(const char *argv0) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) return false;
    std::string exe = (std::filesystem::path(argv0).parent_path() / "augma-player").string();
    std::string fd = std::to_string(pair[1]);
    p->pid = fork();
    if (!p->pid) {
        close(pair[0]);
        setenv("AUGMA_CONTROL_FD", fd.c_str(), 1);
        setenv("AUGMA_PLAYER_DESKTOP", "1", 1);
        execlp(exe.c_str(), exe.c_str(), "--resident", (char *)nullptr);
        _exit(127);
    }
    close(pair[1]);
    p->fd = pair[0];
    return p->pid > 0;
}

static uint8_t parse_format(const std::string &fmt) {
    if (fmt == "ts") return AUGMA_STREAM_FMT_TS;
    if (fmt == "tlv") return AUGMA_STREAM_FMT_TLV;
    return AUGMA_STREAM_FMT_UNKNOWN;
}

bool Transport::play(const std::string &s, const std::string &format) {
    bool url = s.find("://") != std::string::npos;
    uint8_t fmt = parse_format(media_format(s, format));
    uint32_t seq = ++p->seq;
    int events = -1;
    bool ok = false;
    if (url) {
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) return false;
        events = pair[0];
        ok = augma_pctl_send_play_url(p->fd, seq, pair[1], fmt, 0, s.c_str(), "", nullptr, 0) == 0;
        close(pair[1]);
    } else {
        int fd = open(s.c_str(), O_RDONLY);
        if (fd < 0) return false;
        AugmaPctlPlay play{};
        play.format = fmt;
        int fds[1] = { fd };
        ok = augma_ctl_send(p->fd, AUGMA_PCTL_PLAY, seq, &play, sizeof(play), fds, 1) == 0;
        close(fd);
    }
    if (p->events >= 0) close(p->events);
    p->events = ok ? events : -1;
    if (!ok && events >= 0) close(events);
    if (ok) p->queue.clear();
    return ok;
}

bool Transport::stop() {
    p->queue.clear();
    return augma_ctl_send(p->fd, AUGMA_PCTL_STOP, ++p->seq, nullptr, 0, nullptr, 0) == 0;
}

bool Transport::audio() {
    return augma_ctl_send(p->fd, AUGMA_PCTL_AUDIO_NEXT, p->seq, nullptr, 0, nullptr, 0) == 0;
}

static std::string bounded_str(const char *buf, size_t max_len) {
    size_t n = strnlen(buf, max_len);
    return std::string(buf, n);
}

std::string Transport::poll() {
    char buf[8192];
    if (p->events >= 0) {
        while (recv(p->events, buf, sizeof(buf), MSG_DONTWAIT) > 0) {}
    }
    AugmaCtlFrame frame{};
    while (augma_ctl_reader_step(&p->reader, p->fd, &frame) == 1) {
        std::string s;
        switch (frame.hdr.type) {
        case AUGMA_PCTL_READY:
            s = "READY " + std::to_string(frame.hdr.seq);
            break;
        case AUGMA_PCTL_FIRST_FRAME:
            s = "FIRST_FRAME " + std::to_string(frame.hdr.seq);
            break;
        case AUGMA_PCTL_VIDEO_STALLED:
            s = "VIDEO_STALLED " + std::to_string(frame.hdr.seq);
            break;
        case AUGMA_PCTL_VIDEO_RESUMED:
            s = "VIDEO_RESUMED " + std::to_string(frame.hdr.seq);
            break;
        case AUGMA_PCTL_DESKTOP_CLOSED:
            s = "DESKTOP_CLOSED " + std::to_string(frame.hdr.seq);
            break;
        case AUGMA_PCTL_AUDIO_STATUS:
            if (frame.hdr.seq == p->seq && frame.hdr.size == sizeof(AugmaPctlAudioStatus)) {
                AugmaPctlAudioStatus st{};
                memcpy(&st, frame.payload, sizeof(st));
                s = "AUDIO " + std::to_string(st.index) + " " + std::to_string(st.count);
            }
            break;
        case AUGMA_PCTL_AUDIO_MONO:
            if (frame.hdr.seq == p->seq && frame.hdr.size == sizeof(uint32_t)) {
                uint32_t mode = 0;
                memcpy(&mode, frame.payload, sizeof(mode));
                s = "MONO " + std::to_string(mode);
            }
            break;
        case AUGMA_PCTL_STREAM_ERROR:
            if (frame.hdr.size == sizeof(AugmaPctlError)) {
                AugmaPctlError err{};
                memcpy(&err, frame.payload, sizeof(err));
                s = "STREAM_ERROR " + std::to_string(frame.hdr.seq) + " " +
                    bounded_str(err.code, sizeof(err.code));
                std::string detail = bounded_str(err.detail, sizeof(err.detail));
                if (!detail.empty()) s += " " + detail;
            }
            break;
        case AUGMA_PCTL_SESSION_ERROR:
            s = "ERROR " + std::to_string(frame.hdr.seq);
            break;
        default:
            break;
        }
        augma_ctl_frame_close_fds(&frame);
        if (!s.empty() && visible_event(s, p->seq)) {
            if (s.rfind("ERROR ", 0) == 0 && !p->queue.empty() &&
                p->queue.back().rfind("STREAM_ERROR ", 0) == 0) {
                continue;
            }
            p->queue.push_back(std::move(s));
        }
    }
    if (p->queue.empty()) return {};
    std::string event = std::move(p->queue.front());
    p->queue.pop_front();
    return event;
}
#endif
