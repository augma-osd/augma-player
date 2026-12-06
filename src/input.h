#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct http_input;
struct http_input *input_open_fd(int fd, uint32_t seq, int reply_fd);
struct http_input *input_open_url(const char *url, const char *expect_mime,
                                  const char *const *headers, uint16_t n_headers,
                                  uint32_t seq, int reply_fd);
ssize_t input_read(struct http_input *, void *, size_t);
size_t input_bytes_received(const struct http_input *);
int input_has_error(const struct http_input *);
void input_close(struct http_input *);
