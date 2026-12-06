#define _GNU_SOURCE
#include "playback.h"
#include <augma/protocol/ctl.h>
#include <augma/protocol/player_ctl.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <spawn.h>
#include <crt_externs.h>
#include <mach-o/dyld.h>
#endif

static volatile sig_atomic_t stopping;
static void stop_signal(int sig) { (void)sig; stopping = 1; }

static void retire(pid_t *child, int *control)
{
    if (*child > 0) {
        kill(*child, SIGTERM);
        while (waitpid(*child, NULL, 0) < 0 && errno == EINTR) {}
        *child = -1;
    }
    if (*control >= 0) close(*control);
    *control = -1;
}

static void check_child_exit(pid_t *child, int *worker_control, int reply_fd, uint32_t *active_seq)
{
    int status;
    if (*child <= 0) return;
    if (waitpid(*child, &status, WNOHANG) != *child) return;
    if (WIFSIGNALED(status) || (WIFEXITED(status) && WEXITSTATUS(status) != 0)) {
        AugmaPctlError err;
        memset(&err, 0, sizeof(err));
        snprintf(err.code, sizeof(err.code), "ERR_PLAYER_EXIT");
        if (WIFSIGNALED(status))
            snprintf(err.detail, sizeof(err.detail), "player exited by signal %d", WTERMSIG(status));
        else
            snprintf(err.detail, sizeof(err.detail), "player exited with status %d", WEXITSTATUS(status));
        (void)augma_ctl_send(reply_fd, AUGMA_PCTL_SESSION_ERROR, *active_seq, &err, sizeof(err), NULL, 0);
    }
    *child = -1;
    if (*worker_control >= 0) close(*worker_control);
    *worker_control = -1;
    *active_seq = 0;
}

#ifdef __APPLE__
static void clear_cloexec(int fd)
{
    if (fd < 0) return;
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0 && (flags & FD_CLOEXEC))
        (void)fcntl(fd, F_SETFD, flags & ~FD_CLOEXEC);
}
#endif

static int valid_format(uint8_t fmt)
{
    return fmt == AUGMA_STREAM_FMT_UNKNOWN ||
           fmt == AUGMA_STREAM_FMT_TS ||
           fmt == AUGMA_STREAM_FMT_TLV;
}

int main(int argc, char **argv)
{
#ifdef __APPLE__
    if (argc == 4 && !strcmp(argv[1], "--session")) {
        signal(SIGPIPE, SIG_IGN);
        return run_session_worker(atoi(argv[2]), atoi(argv[3]));
    }
#endif
    if (argc != 2 || strcmp(argv[1], "--resident")) {
        fprintf(stderr, "usage: %s --resident\n", argv[0]);
        return 1;
    }
    const char *env = getenv("AUGMA_CONTROL_FD");
    if (!env) {
        fprintf(stderr, "AUGMA_CONTROL_FD is required\n");
        return 1;
    }
    int fd = atoi(env);
    int worker_control = -1;
    pid_t child = -1;
    uint32_t active_seq = 0;
    int have_volume = 0;
    AugmaPctlVolume cached_volume = { 100, 0, 32768 };

    signal(SIGTERM, stop_signal);
    signal(SIGINT, stop_signal);
    signal(SIGPIPE, SIG_IGN);

    AugmaPctlHello hello;
    memset(&hello, 0, sizeof(hello));
    hello.caps = AUGMA_CAP_RESIDENT | AUGMA_CAP_PLAYER_URL | AUGMA_CAP_AUDIO_NEXT |
                 AUGMA_CAP_VIDEO_RECT | AUGMA_CAP_VOLUME | AUGMA_CAP_DBCAST_FEED;
    snprintf(hello.impl_name, sizeof(hello.impl_name), "augma-player");
    if (augma_ctl_send(fd, AUGMA_PCTL_HELLO, 0, &hello, sizeof(hello), NULL, 0) < 0)
        return 1;

    AugmaCtlReader reader;
    augma_ctl_reader_init(&reader);

    while (!stopping) {
        struct pollfd p = { fd, POLLIN, 0 };
        int r = poll(&p, 1, 100);
        check_child_exit(&child, &worker_control, fd, &active_seq);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) continue;

        for (;;) {
            AugmaCtlFrame frame;
            int step = augma_ctl_reader_step(&reader, fd, &frame);
            if (step == 0) break;
            if (step < 0) {
                stopping = 1;
                break;
            }

            if (frame.hdr.type == AUGMA_PCTL_PLAY || frame.hdr.type == AUGMA_PCTL_PLAY_URL) {
                int ok = 0;
                if (frame.hdr.type == AUGMA_PCTL_PLAY) {
                    if (frame.hdr.size == sizeof(AugmaPctlPlay) &&
                        (frame.hdr.n_fds == 1 || frame.hdr.n_fds == 2)) {
                        AugmaPctlPlay play;
                        memcpy(&play, frame.payload, sizeof(play));
                        ok = valid_format(play.format);
                    }
                } else {
                    AugmaPctlPlayUrlHdr ph;
                    if (frame.hdr.n_fds <= 1 &&
                        augma_pctl_parse_play_url(frame.payload, frame.hdr.size, &ph,
                                                  NULL, NULL, NULL, 0) == 0) {
                        ok = valid_format(ph.format);
                    }
                }

                if (ok) {
                    retire(&child, &worker_control);
                    int pair[2];
                    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) {
                        augma_ctl_frame_close_fds(&frame);
                        augma_ctl_reader_destroy(&reader);
                        return 1;
                    }
#ifdef __APPLE__
                    clear_cloexec(pair[1]);
                    clear_cloexec(fd);
                    char exe_path[4096];
                    uint32_t exe_size = sizeof(exe_path);
                    const char *exec_target = (_NSGetExecutablePath(exe_path, &exe_size) == 0) ? exe_path : argv[0];
                    char numbers[2][16];
                    snprintf(numbers[0], sizeof(numbers[0]), "%d", pair[1]);
                    snprintf(numbers[1], sizeof(numbers[1]), "%d", fd);
                    char *worker[] = { (char *)exec_target, "--session", numbers[0], numbers[1], NULL };
                    posix_spawn_file_actions_t actions;
                    posix_spawn_file_actions_init(&actions);
                    posix_spawn_file_actions_addclose(&actions, pair[0]);
                    int rc = posix_spawnp(&child, exec_target, &actions, NULL, worker, *_NSGetEnviron());
                    posix_spawn_file_actions_destroy(&actions);
                    if (rc) child = -1;
#else
                    child = fork();
                    if (child == 0) {
                        close(pair[0]);
                        augma_ctl_frame_close_fds(&frame);
                        augma_ctl_reader_destroy(&reader);
                        signal(SIGTERM, SIG_DFL);
                        signal(SIGINT, SIG_DFL);
                        int result = run_session_worker(pair[1], fd);
                        _exit(result ? 1 : 0);
                    }
#endif
                    close(pair[1]);
                    if (child < 0) {
                        close(pair[0]);
                        augma_ctl_frame_close_fds(&frame);
                        augma_ctl_reader_destroy(&reader);
                        return 1;
                    }
                    worker_control = pair[0];
                    active_seq = frame.hdr.seq;
                    (void)augma_ctl_send(fd, AUGMA_PCTL_READY, frame.hdr.seq, NULL, 0, NULL, 0);
                    (void)augma_ctl_send(worker_control, frame.hdr.type, frame.hdr.seq,
                                         frame.payload, frame.hdr.size,
                                         frame.hdr.n_fds ? frame.fds : NULL, frame.hdr.n_fds);
                    if (have_volume) {
                        (void)augma_ctl_send(worker_control, AUGMA_PCTL_VOLUME, 0,
                                             &cached_volume, sizeof(cached_volume), NULL, 0);
                    }
                }
            } else if (frame.hdr.type == AUGMA_PCTL_STOP) {
                retire(&child, &worker_control);
                active_seq = 0;
                (void)augma_ctl_send(fd, AUGMA_PCTL_READY, frame.hdr.seq, NULL, 0, NULL, 0);
            } else if (frame.hdr.type == AUGMA_PCTL_VOLUME) {
                if (frame.hdr.size == sizeof(AugmaPctlVolume)) {
                    memcpy(&cached_volume, frame.payload, sizeof(cached_volume));
                    have_volume = 1;
                    if (worker_control >= 0) {
                        (void)augma_ctl_send(worker_control, AUGMA_PCTL_VOLUME, 0,
                                             &cached_volume, sizeof(cached_volume), NULL, 0);
                    }
                }
            } else if (worker_control >= 0 &&
                       (frame.hdr.seq == 0 || frame.hdr.seq == active_seq)) {
                if (frame.hdr.type == AUGMA_PCTL_VIDEO_RECT &&
                    frame.hdr.size == sizeof(AugmaVideoRectMsg)) {
                    (void)augma_ctl_send(worker_control, AUGMA_PCTL_VIDEO_RECT, frame.hdr.seq,
                                         frame.payload, frame.hdr.size, NULL, 0);
                } else if (frame.hdr.type == AUGMA_PCTL_AUDIO_NEXT) {
                    (void)augma_ctl_send(worker_control, AUGMA_PCTL_AUDIO_NEXT, frame.hdr.seq,
                                         NULL, 0, NULL, 0);
                } else if (frame.hdr.type == AUGMA_PCTL_FEED_ATTACH &&
                           frame.hdr.n_fds == 1 && frame.fds[0] >= 0) {
                    (void)augma_ctl_send(worker_control, AUGMA_PCTL_FEED_ATTACH, frame.hdr.seq,
                                         NULL, 0, frame.fds, 1);
                } else if (frame.hdr.type == AUGMA_PCTL_FEED_DETACH) {
                    (void)augma_ctl_send(worker_control, AUGMA_PCTL_FEED_DETACH, frame.hdr.seq,
                                         NULL, 0, NULL, 0);
                }
            }

            augma_ctl_frame_close_fds(&frame);
            if (stopping) break;
        }
    }

    retire(&child, &worker_control);
    augma_ctl_reader_destroy(&reader);
    return 0;
}
