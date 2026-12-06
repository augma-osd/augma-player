#pragma once
#include <stdint.h>

int run_session_worker(int control_fd, int reply_fd);
int augma_reply_send(int reply_fd, uint16_t type, uint32_t seq, const void *payload, uint32_t size);
