#pragma once
#include <stddef.h>
#include <stdint.h>

struct data_broadcast;
struct video_rect;
struct data_broadcast *data_broadcast_new(unsigned long session_seq, const char *socket_path, int control_fd);
void data_broadcast_free(struct data_broadcast *d);
void data_broadcast_event(struct data_broadcast *d, uint32_t type, const void *data, size_t size);
void data_broadcast_command(struct data_broadcast *d, const char *command);
void data_broadcast_pump(struct data_broadcast *d, struct video_rect *rect);
