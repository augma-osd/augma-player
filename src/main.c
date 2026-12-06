#define _GNU_SOURCE
#include "playback.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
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

int main(int argc, char **argv)
{
#ifdef __APPLE__
    if (argc == 6 && !strcmp(argv[1], "--session")) {
        int control = atoi(argv[4]);
        char request[8192];
        ssize_t n = recv(control, request, sizeof(request)-1, 0);
        if (n <= 0) return 1;
        request[n] = 0;
        return run_session(request, atoi(argv[2]), atoi(argv[3]), control, atoi(argv[5]));
    }
#endif
    if (argc != 2 || strcmp(argv[1], "--resident")) {
        fprintf(stderr, "usage: %s --resident\n", argv[0]);
        return 1;
    }
    const char *env = getenv("AUGMA_CONTROL_FD");
    if (!env) { fprintf(stderr, "AUGMA_CONTROL_FD is required\n"); return 1; }
    int fd = atoi(env), worker_control = -1;
    pid_t child = -1;
    unsigned long active_seq = 0;
    signal(SIGTERM, stop_signal);
    signal(SIGINT, stop_signal);
    signal(SIGPIPE, SIG_IGN);
    while (!stopping) {
        struct pollfd p = { fd, POLLIN, 0 };
        int r = poll(&p, 1, 100);
        int status;
        if (child > 0 && waitpid(child, &status, WNOHANG) == child) {
            if (WIFSIGNALED(status) || (WIFEXITED(status) && WEXITSTATUS(status) != 0)) {
                char reply[64];
                int len = snprintf(reply, sizeof(reply), "ERROR %lu", active_seq);
                send(fd, reply, len, 0);
            }
            child = -1; close(worker_control); worker_control = -1;
        }
        if (r <= 0) continue;
        char command[8192];
        char ancillary[CMSG_SPACE(2 * sizeof(int))];
        struct iovec iov = { command, sizeof(command) - 1 };
        struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1,
            .msg_control = ancillary, .msg_controllen = sizeof(ancillary) };
        ssize_t n = recvmsg(fd, &msg, 0);
        if (n <= 0) break;
        command[n] = 0;
        int fds[2] = {-1, -1}, count = 0;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                size_t nfds = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                int *pfd = (int *)CMSG_DATA(c);
                for (size_t i = 0; i < nfds; i++) {
                    if (count < 2) fds[count++] = pfd[i]; else close(pfd[i]);
                }
            }
        }
        unsigned long seq;
        char format[8];
        int is_url = !strncmp(command, "PLAYURL ", 8);
        int is_play = !strncmp(command, "PLAY ", 5);
        if (is_url || is_play) {
            if (sscanf(command + (is_url ? 8 : 5), "%lu %7s", &seq, format) == 2 &&
                (!strcmp(format, "ts") || !strcmp(format, "tlv") || !strcmp(format, "auto")) && count >= 1) {
                retire(&child, &worker_control);
                int pair[2];
                if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) < 0) return 1;
#ifdef __APPLE__
                char numbers[4][16];
                int args[] = {is_url ? -1 : fds[0], is_url ? fds[0] : fds[1], pair[1], fd};
                for (int i=0; i<4; ++i) snprintf(numbers[i], sizeof(numbers[i]), "%d", args[i]);
                char *worker[] = {argv[0], "--session", numbers[0], numbers[1], numbers[2], numbers[3], NULL};
                posix_spawn_file_actions_t actions;
                posix_spawn_file_actions_init(&actions);
                posix_spawn_file_actions_addclose(&actions, pair[0]);
                int rc = posix_spawnp(&child, argv[0], &actions, NULL, worker, *_NSGetEnviron());
                posix_spawn_file_actions_destroy(&actions);
                if (rc) child = -1;
#else
                child = fork();
                if (child == 0) {
                    close(pair[0]);
                    signal(SIGTERM, SIG_DFL);
                    signal(SIGINT, SIG_DFL);
                    char start;
                    if (recv(pair[1], &start, 1, 0) != 1) _exit(1);
                    int result = run_session(command, is_url ? -1 : fds[0],
                                             is_url ? fds[0] : fds[1], pair[1], fd);
                    _exit(result ? 1 : 0);
                }
#endif
                close(pair[1]);
                if (child < 0) { close(pair[0]); return 1; }
                worker_control = pair[0];
                active_seq = seq;
                char reply[64];
                int len = snprintf(reply, sizeof(reply), "READY %lu", seq);
                send(fd, reply, len, 0);
#ifdef __APPLE__
                send(pair[0], command, n, 0);
#else
                send(pair[0], "S", 1, 0);
#endif
            }
        } else if (sscanf(command, "STOP %lu", &seq) == 1) {
            retire(&child, &worker_control);
            char reply[64];
            int len = snprintf(reply, sizeof(reply), "READY %lu", seq);
            send(fd, reply, len, 0);
        } else if (worker_control >= 0) {
            send(worker_control, command, n, 0);
        }
        for (int i = 0; i < count; i++) close(fds[i]);
    }
    retire(&child, &worker_control);
    return 0;
}
