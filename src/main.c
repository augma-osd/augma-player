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
                !strcmp(format, "ts") && count >= 1) {
                retire(&child, &worker_control);
                int pair[2];
                if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) < 0) return 1;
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
                close(pair[1]);
                if (child < 0) { close(pair[0]); return 1; }
                worker_control = pair[0];
                active_seq = seq;
                char reply[64];
                int len = snprintf(reply, sizeof(reply), "READY %lu", seq);
                send(fd, reply, len, 0);
                send(pair[0], "S", 1, 0);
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
