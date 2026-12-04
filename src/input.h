#pragma once
#include <stddef.h>
#include <sys/types.h>
struct http_input;
struct http_input *input_open(const char *request, unsigned long seq, int fd, int control_fd);
ssize_t input_read(struct http_input *, void *, size_t);
void input_close(struct http_input *);
